package com.limelight.local.library

import android.app.Application
import androidx.room.Room
import com.limelight.R
import com.limelight.local.WebDav
import com.limelight.local.media.LocalVideoSource
import com.limelight.local.media.SourceUnavailableException
import com.limelight.local.media.WallDatabase
import com.limelight.local.media.WatchProgress
import com.limelight.local.media.WebDavSource
import com.limelight.local.wall.resolveLibraryPlaybackInfo
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.test.advanceTimeBy
import kotlinx.coroutines.test.runCurrent
import kotlinx.coroutines.test.runTest
import java.io.IOException
import java.util.concurrent.atomic.AtomicInteger
import okhttp3.mockwebserver.MockResponse
import okhttp3.mockwebserver.MockWebServer
import okhttp3.mockwebserver.SocketPolicy
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class LibraryUiLogicTest {

    private lateinit var app: Application
    private lateinit var db: WallDatabase

    @Before
    fun setUp() {
        app = RuntimeEnvironment.getApplication()
        db = Room.inMemoryDatabaseBuilder(app, WallDatabase::class.java)
            .allowMainThreadQueries()
            .build()
    }

    @After
    fun tearDown() {
        db.close()
    }

    // ---- GeneratedPosterSpec ----

    @Test
    fun generatedPosterSpec_hasExactEightTintsAndDeterministicSelection() {
        assertEquals(8, GeneratedPosterSpec.TINT_HEXES.size)
        val first = GeneratedPosterSpec.tintColorHex("tmdb:movie:438631")
        val second = GeneratedPosterSpec.tintColorHex("tmdb:movie:438631")
        assertEquals(first, second)
        assertTrue(first in GeneratedPosterSpec.TINT_HEXES)
        // Edge hash: String with Int.MIN_VALUE hashCode ("polygenelubricants") must not throw
        val minHashTint = GeneratedPosterSpec.tintColorHex("polygenelubricants")
        assertTrue(minHashTint in GeneratedPosterSpec.TINT_HEXES)
    }

    @Test
    fun generatedPosterSpec_monogramHandlesCjkLatinPunctuationAndBlank() {
        assertEquals("沙", GeneratedPosterSpec.monogram("沙丘"))
        assertEquals("D", GeneratedPosterSpec.monogram("dune"))
        assertEquals("2", GeneratedPosterSpec.monogram("  [2001] Space Odyssey"))
        assertEquals("", GeneratedPosterSpec.monogram("   "))
    }

    // ---- FileKeyCodec ----

    @Test
    fun fileKeyCodec_losslessRoundTripWithSlashesAndColons_andLegacyFallback() {
        val pairs = listOf(
            LocalVideoSource.ID to "v:42",
            WebDavSource.ID to "/Movies/Dune (2021)/Dune.2021.2160p.mkv",
            "plugin:jellyfin:1" to "item:abc/def:99",
        )
        for ((src, item) in pairs) {
            val encoded = FileKeyCodec.encode(src, item)
            assertEquals(src to item, FileKeyCodec.decode(encoded))
        }
        // Legacy format "<sourceId>/<itemId>" still decodes cleanly
        assertEquals("webdav" to "/Movies/a.mkv", FileKeyCodec.decode("webdav//Movies/a.mkv"))
        assertEquals("local" to "v:9", FileKeyCodec.decode("local/v:9"))
        assertNull(FileKeyCodec.decode(null))
        assertNull(FileKeyCodec.decode(""))
    }

    // ---- LibraryWatchState ----

    @Test
    fun watchState_distinguishesResumableWatchedAndUnstarted() {
        val unstarted = WatchProgress("local", "v:1", "Film", positionMs = 15_000L, durationMs = 7_200_000L, updatedAt = 1L)
        assertFalse(LibraryWatchState.isResumable(unstarted))
        assertFalse(LibraryWatchState.isWatched(unstarted))

        val mid = WatchProgress("local", "v:1", "Film", positionMs = 1_800_000L, durationMs = 7_200_000L, updatedAt = 2L)
        assertTrue(LibraryWatchState.isResumable(mid))
        assertFalse(LibraryWatchState.isWatched(mid))

        val nearEnd = WatchProgress("local", "v:1", "Film", positionMs = 7_000_000L, durationMs = 7_200_000L, updatedAt = 3L)
        assertFalse(LibraryWatchState.isResumable(nearEnd))
        assertTrue(LibraryWatchState.isWatched(nearEnd))

        // Exact spec boundary: remaining == max(60s, 5%) is STILL resumable (not watched); < max(60s, 5%) is watched
        val exact5Pct = WatchProgress("local", "v:1", "Film", positionMs = 6_840_000L, durationMs = 7_200_000L, updatedAt = 4L)
        assertTrue(LibraryWatchState.isResumable(exact5Pct))
        assertFalse(LibraryWatchState.isWatched(exact5Pct))

        val below5Pct = WatchProgress("local", "v:1", "Film", positionMs = 6_840_001L, durationMs = 7_200_000L, updatedAt = 5L)
        assertFalse(LibraryWatchState.isResumable(below5Pct))
        assertTrue(LibraryWatchState.isWatched(below5Pct))

        // Must watch >= 30s to count as watched unless positionMs >= durationMs (100% / marked watched)
        val under30sOf50s = WatchProgress("local", "v:2", "Clip", positionMs = 29_999L, durationMs = 50_000L, updatedAt = 6L)
        val at30sOf50s = WatchProgress("local", "v:2", "Clip", positionMs = 30_000L, durationMs = 50_000L, updatedAt = 7L)
        assertFalse(LibraryWatchState.isWatched(under30sOf50s))
        assertTrue(LibraryWatchState.isWatched(at30sOf50s))

        val shortMarkedWatched = WatchProgress("local", "v:3", "Short", positionMs = 20_000L, durationMs = 20_000L, updatedAt = 8L)
        val shortEarly = WatchProgress("local", "v:3", "Short", positionMs = 2_000L, durationMs = 20_000L, updatedAt = 9L)
        assertTrue(LibraryWatchState.isWatched(shortMarkedWatched))
        assertFalse(LibraryWatchState.isWatched(shortEarly))
    }

    // ---- LibraryVersionSelector ----

    @Test
    fun movieVersionSelector_respectsStrictPriorityOrder() {
        val local1080 = sampleMovieFile(LocalVideoSource.ID, "v:1", height = 1080, sizeBytes = 4_000_000_000L)
        val webdav4k = sampleMovieFile(WebDavSource.ID, "/Dune.4K.mkv", height = 2160, sizeBytes = 20_000_000_000L)
        val webdav720 = sampleMovieFile(WebDavSource.ID, "/Dune.720p.mkv", height = 720, sizeBytes = 2_000_000_000L)
        val files = listOf(webdav720, webdav4k, local1080)
        val sourceOrder = listOf(LocalVideoSource.ID, WebDavSource.ID)

        // 4. Resolution within same source when only WebDAV files present
        assertEquals(
            webdav4k,
            LibraryVersionSelector.pickDefaultVersion(listOf(webdav720, webdav4k), null, emptyMap(), sourceOrder),
        )

        // 3. Source order beats resolution when neither has progress or explicit pref
        assertEquals(
            local1080,
            LibraryVersionSelector.pickDefaultVersion(files, null, emptyMap(), sourceOrder),
        )

        // 2. Most recently played beats source order
        val progressMap = mapOf(
            (WebDavSource.ID to webdav4k.itemId) to WatchProgress(
                WebDavSource.ID, webdav4k.itemId, "Dune", 1_200_000L, 9_000_000L, updatedAt = 500L,
            ),
        )
        assertEquals(
            webdav4k,
            LibraryVersionSelector.pickDefaultVersion(files, null, progressMap, sourceOrder),
        )

        // 1. User's explicit preferredFile beats everything else
        val prefs = TitlePrefsEntity(
            titleKey = "tmdb:movie:438631",
            preferredFile = FileKeyCodec.encode(WebDavSource.ID, webdav720.itemId),
        )
        assertEquals(
            webdav720,
            LibraryVersionSelector.pickDefaultVersion(files, prefs, progressMap, sourceOrder),
        )
    }

    @Test
    fun movieVersionSelector_twoPercentDurationCarryOverBoundary() {
        val fromFile = sampleMovieFile(WebDavSource.ID, "/Dune.4K.mkv", height = 2160, durationMs = 10_000_000L)
        val fromProgress = WatchProgress(
            WebDavSource.ID, fromFile.itemId, "Dune", positionMs = 4_000_000L, durationMs = 10_000_000L, updatedAt = 100L,
        )

        // 1.9% diff -> carries over 4_000_000L
        val closeFile = sampleMovieFile(LocalVideoSource.ID, "v:1", height = 1080, durationMs = 10_190_000L)
        assertTrue(LibraryVersionSelector.areDurationsWithinTwoPercent(fromFile, fromProgress, closeFile, null))
        assertEquals(
            4_000_000L,
            LibraryVersionSelector.computeSwitchResumePositionMs(fromFile, fromProgress, closeFile, null),
        )

        // Exact 2.0% diff (200_000 / 10_000_000 == 0.02, NOT strictly < 0.02) -> does NOT carry over
        val exactTwoPct = sampleMovieFile(LocalVideoSource.ID, "v:2", height = 1080, durationMs = 9_800_000L)
        assertFalse(LibraryVersionSelector.areDurationsWithinTwoPercent(fromFile, fromProgress, exactTwoPct, null))
        assertEquals(
            0L,
            LibraryVersionSelector.computeSwitchResumePositionMs(fromFile, fromProgress, exactTwoPct, null),
        )

        // 5% diff (director's cut) with its own resumable progress -> uses target's own progress
        val dirCut = sampleMovieFile(LocalVideoSource.ID, "v:3", height = 1080, durationMs = 10_500_000L)
        val dirCutProg = WatchProgress(
            LocalVideoSource.ID, dirCut.itemId, "Dune", positionMs = 1_500_000L, durationMs = 10_500_000L, updatedAt = 50L,
        )
        assertEquals(
            1_500_000L,
            LibraryVersionSelector.computeSwitchResumePositionMs(fromFile, fromProgress, dirCut, dirCutProg),
        )

        // Unknown target duration -> does NOT carry over
        val unknownDur = sampleMovieFile(LocalVideoSource.ID, "v:4", height = 1080, durationMs = null)
        assertFalse(LibraryVersionSelector.areDurationsWithinTwoPercent(fromFile, fromProgress, unknownDur, null))
        assertEquals(
            0L,
            LibraryVersionSelector.computeSwitchResumePositionMs(fromFile, fromProgress, unknownDur, null),
        )

        // Fallback version skips unavailable sources
        val fallback = LibraryVersionSelector.pickFallbackVersion(
            current = fromFile,
            files = listOf(fromFile, closeFile),
            sourceOrder = listOf(WebDavSource.ID, LocalVideoSource.ID),
            unavailableSourceIds = setOf(WebDavSource.ID),
        )
        assertEquals(closeFile, fallback)
        assertNull(
            LibraryVersionSelector.pickFallbackVersion(
                current = fromFile,
                files = listOf(fromFile, closeFile),
                sourceOrder = listOf(WebDavSource.ID, LocalVideoSource.ID),
                unavailableSourceIds = setOf(WebDavSource.ID, LocalVideoSource.ID),
            ),
        )
    }

    // ---- LibrarySeriesResolver ----

    @Test
    fun seriesResolver_mergesSourcesFillsGapsOrdersSpecialsLastAndPicksNextTarget() {
        val files = listOf(
            // Preferred source "webdav" has S01E01 (1080p & 2160p) and S01E03; missing S01E02!
            sampleEpFile(WebDavSource.ID, "/Show/S01E01.1080p.mkv", season = 1, episode = 1, height = 1080),
            sampleEpFile(WebDavSource.ID, "/Show/S01E01.2160p.mkv", season = 1, episode = 1, height = 2160),
            sampleEpFile(WebDavSource.ID, "/Show/S01E03.mkv", season = 1, episode = 3, height = 2160),
            // Local source has S01E02 (gap filler!) and S02E01 + Specials S00E01
            sampleEpFile(LocalVideoSource.ID, "v:102", season = 1, episode = 2, height = 1080),
            sampleEpFile(LocalVideoSource.ID, "v:201", season = 2, episode = 1, height = 1080),
            sampleEpFile(LocalVideoSource.ID, "v:001", season = 0, episode = 1, height = 1080),
        )
        val seasonsMeta = listOf(
            TitleSeasonEntity("tmdb:tv:100", season = 0, name = "Specials", episodeCount = 2),
            TitleSeasonEntity("tmdb:tv:100", season = 1, name = "Season 1", episodeCount = 12),
            TitleSeasonEntity("tmdb:tv:100", season = 2, name = "Season 2", episodeCount = 10),
        )
        val prefs = TitlePrefsEntity(titleKey = "tmdb:tv:100", preferredSourceId = WebDavSource.ID)

        // User finished S01E01 on WebDAV -> primary target should advance to S01E02 (gap-filled from Local!)
        val progress = mapOf(
            (WebDavSource.ID to "/Show/S01E01.2160p.mkv") to WatchProgress(
                WebDavSource.ID, "/Show/S01E01.2160p.mkv", "Show", 2_700_000L, 2_700_000L, updatedAt = 1000L,
            ),
        )

        val resolved = LibrarySeriesResolver.resolve(
            files = files,
            seasonsMeta = seasonsMeta,
            episodesMeta = emptyList(),
            prefs = prefs,
            progressByFile = progress,
            sourceOrder = listOf(LocalVideoSource.ID, WebDavSource.ID),
        )

        assertTrue(resolved.hasMultipleSources)
        assertEquals(WebDavSource.ID, resolved.effectivePreferredSourceId)
        // Regular seasons ascending, Specials (0) last
        assertEquals(listOf(1, 2, 0), resolved.seasons.map { it.seasonNumber })

        val s1 = resolved.season(1)!!
        assertEquals(3, s1.ownedCount)
        assertEquals(12, s1.tmdbEpisodeCount)
        // S01E01 picks 2160p within preferred source
        assertEquals("/Show/S01E01.2160p.mkv", s1.episodes[0].file.itemId)
        // S01E02 auto-filled from Local
        assertEquals(LocalVideoSource.ID, s1.episodes[1].file.sourceId)
        assertEquals("v:102", s1.episodes[1].file.itemId)
        // Primary target advances to S01E02
        val target = resolved.primaryTarget!!
        assertEquals(SeriesTargetAction.PLAY_NEXT, target.action)
        assertEquals(1, target.seasonNumber)
        assertEquals(2, target.episode.episodeNumber)
        // Scroll index leaves 1 watched episode (S01E01) peeking on the left -> index 0
        assertEquals(0, resolved.initialScrollIndexFor(1))

        // Finishing last regular episode (S02E01) must NOT auto-roll into Specials (season 0)
        val finishedAllRegular = mapOf(
            (LocalVideoSource.ID to "v:201") to WatchProgress(
                LocalVideoSource.ID, "v:201", "Show", 2_700_000L, 2_700_000L, updatedAt = 5000L,
            ),
        )
        val afterFinal = LibrarySeriesResolver.resolve(
            files = files,
            seasonsMeta = seasonsMeta,
            episodesMeta = emptyList(),
            prefs = prefs,
            progressByFile = finishedAllRegular,
            sourceOrder = listOf(LocalVideoSource.ID, WebDavSource.ID),
        )
        val afterTarget = afterFinal.primaryTarget
        assertNotNull(afterTarget)
        assertEquals(1, afterTarget!!.seasonNumber)
        assertEquals(1, afterTarget.episode.episodeNumber)
    }

    // ---- Confidence & Rating & Deduplication ----

    @Test
    fun confidenceAndRatingThresholds_matchSpecBoundaries() {
        val low59 = sampleMovieFile("local", "v:1", confidence = 0.59f)
        val low60 = sampleMovieFile("local", "v:2", confidence = 0.60f)
        val low84 = sampleMovieFile("local", "v:3", confidence = 0.84f)
        val high85 = sampleMovieFile("local", "v:4", confidence = 0.85f)
        val locked70 = sampleMovieFile("local", "v:5", confidence = 0.70f, locked = true)
        val user70 = sampleMovieFile("local", "v:6", confidence = 0.70f, matchSource = MatchSource.USER.name)

        assertFalse(LibraryConfidence.isLowConfidence(low59))
        assertTrue(LibraryConfidence.isLowConfidence(low60))
        assertTrue(LibraryConfidence.isLowConfidence(low84))
        assertFalse(LibraryConfidence.isLowConfidence(high85))
        assertFalse(LibraryConfidence.isLowConfidence(locked70))
        assertFalse(LibraryConfidence.isLowConfidence(user70))

        assertNull(LibraryRating.displayRating(8.5f, voteCount = 19, provider = "tmdb"))
        assertEquals(8.5f, LibraryRating.displayRating(8.5f, voteCount = 20, provider = "tmdb"))
        assertNull(LibraryRating.displayRating(8.5f, voteCount = null, provider = "tmdb"))
        assertNull(LibraryRating.displayRating(8.5f, voteCount = 19, provider = TmdbProvider.PROVIDER_TMDB))
        assertEquals(8.5f, LibraryRating.displayRating(8.5f, voteCount = 20, provider = TmdbProvider.PROVIDER_TMDB))
        assertNull(LibraryRating.displayRating(8.5f, voteCount = null, provider = TmdbProvider.PROVIDER_TMDB))
        assertEquals(7.8f, LibraryRating.displayRating(7.8f, voteCount = null, provider = NfoProvider.PROVIDER_NFO))
        assertEquals(7.8f, LibraryRating.displayRating(7.8f, voteCount = null, provider = "nfo"))
        assertEquals(7.8f, LibraryRating.displayRating(7.8f, voteCount = null, provider = null))
    }

    @Test
    fun ratingSort_hidesNullVoteTmdbRegardlessOfProviderCaseAndProjectsProvider() = runBlocking {
        fun titleRow(key: String, rating: Float, votes: Int?, provider: String, added: Long) = TitleEntity(
            titleKey = key, kind = TitleKind.MOVIE.name, title = key, year = 2024,
            rating = rating, voteCount = votes, language = "zh-CN", provider = provider,
            fetchedAt = 100L, addedAt = 100L, lastAddedAt = added,
        )
        db.titles().upsertAll(
            listOf(
                titleRow("tmdb:movie:null-upper", 9.0f, null, TmdbProvider.PROVIDER_TMDB, 500L),
                titleRow("tmdb:movie:null-lower", 8.9f, null, "tmdb", 400L),
                titleRow("tmdb:movie:low-votes", 9.4f, 5, TmdbProvider.PROVIDER_TMDB, 300L),
                titleRow("tmdb:movie:supported", 7.5f, 50, TmdbProvider.PROVIDER_TMDB, 200L),
                titleRow("nfo:movie:null-votes", 8.0f, null, NfoProvider.PROVIDER_NFO, 100L),
                titleRow("tmdb:movie:hidden", 9.9f, 5000, TmdbProvider.PROVIDER_TMDB, 600L),
            ),
        )
        db.libraryFiles().upsertAll(
            listOf(
                sampleMovieFile(LocalVideoSource.ID, "v:10", titleKey = "tmdb:movie:null-upper"),
                sampleMovieFile(LocalVideoSource.ID, "v:11", titleKey = "tmdb:movie:null-lower"),
                sampleMovieFile(LocalVideoSource.ID, "v:12", titleKey = "tmdb:movie:low-votes"),
                sampleMovieFile(LocalVideoSource.ID, "v:13", titleKey = "tmdb:movie:supported"),
                sampleMovieFile(LocalVideoSource.ID, "v:14", titleKey = "nfo:movie:null-votes"),
                sampleMovieFile("smb:hidden", "v:15", titleKey = "tmdb:movie:hidden"),
            ),
        )
        db.privacy().replaceExcluded(listOf("smb:hidden"))

        val rows = db.titles().queryActiveTitlePageByRating(TitleKind.MOVIE.name, null, 10, 0)
        assertEquals(
            listOf("nfo:movie:null-votes", "tmdb:movie:supported", "tmdb:movie:low-votes", "tmdb:movie:null-upper", "tmdb:movie:null-lower"),
            rows.map { it.titleKey },
        )
        val byKey = rows.associateBy { it.titleKey }
        assertEquals(TmdbProvider.PROVIDER_TMDB, byKey["tmdb:movie:null-upper"]?.provider)
        assertNull(LibraryRating.displayRating(byKey.getValue("tmdb:movie:null-upper")))
        assertNull(LibraryRating.displayRating(byKey.getValue("tmdb:movie:null-lower")))
        assertEquals(7.5f, LibraryRating.displayRating(byKey.getValue("tmdb:movie:supported")))
        assertEquals(8.0f, LibraryRating.displayRating(byKey.getValue("nfo:movie:null-votes")))
        assertEquals(TmdbProvider.PROVIDER_TMDB, db.titles().queryHomeRecentTitles(10).first().provider)
    }

    // ---- Room DAO Pagination, Multi-Source Filter, Sorting, Playback Facts & Scale ----

    @Test
    fun roomPagination_multiSourceFilteringSortingAndPlaybackFacts() = runBlocking {
        val titleDao = db.titles()
        val fileDao = db.libraryFiles()
        val progressDao = db.progress()

        // Movie A exists on BOTH local and webdav; Movie B only on webdav (low votes); Movie C only on local
        titleDao.upsertAll(
            listOf(
                TitleEntity(
                    titleKey = "tmdb:movie:1",
                    kind = TitleKind.MOVIE.name,
                    title = "B Film",
                    year = 2021,
                    rating = 8.4f,
                    voteCount = 2500,
                    language = "zh-CN",
                    provider = "tmdb",
                    fetchedAt = 100L,
                    addedAt = 100L,
                    lastAddedAt = 300L,
                ),
                TitleEntity(
                    titleKey = "tmdb:movie:2",
                    kind = TitleKind.MOVIE.name,
                    title = "A Film",
                    year = 2024,
                    rating = 9.5f,
                    voteCount = 12, // < 20 votes -> must sort AFTER rated movies!
                    language = "zh-CN",
                    provider = "tmdb",
                    fetchedAt = 100L,
                    addedAt = 100L,
                    lastAddedAt = 100L,
                ),
                TitleEntity(
                    titleKey = "tmdb:movie:3",
                    kind = TitleKind.MOVIE.name,
                    title = "C Film",
                    year = 2019,
                    rating = 7.9f,
                    voteCount = 500,
                    language = "zh-CN",
                    provider = "tmdb",
                    fetchedAt = 100L,
                    addedAt = 100L,
                    lastAddedAt = 200L,
                ),
            ),
        )
        fileDao.upsertAll(
            listOf(
                sampleMovieFile(LocalVideoSource.ID, "v:1", titleKey = "tmdb:movie:1", height = 1080, durationMs = null),
                sampleMovieFile(WebDavSource.ID, "/B.mkv", titleKey = "tmdb:movie:1", height = 2160),
                sampleMovieFile(WebDavSource.ID, "/A.mkv", titleKey = "tmdb:movie:2", height = 1080),
                sampleMovieFile(LocalVideoSource.ID, "v:3", titleKey = "tmdb:movie:3", height = 1080),
                // One Other video (`titleKey == null`)
                LibraryFileEntity(
                    sourceId = LocalVideoSource.ID,
                    itemId = "v:99",
                    folderPath = "/DCIM",
                    fileName = "Trip_2025.mp4",
                    sizeBytes = 500_000_000L,
                    modifiedAt = 500L,
                    parsedTitle = "Trip 2025",
                    parsedYear = 2025,
                    guessKind = GuessKind.OTHER.name,
                    titleKey = null,
                    matchState = MatchState.OTHER.name,
                    matchSource = MatchSource.NONE.name,
                    confidence = 0f,
                    locked = false,
                    firstSeenAt = 500L,
                    lastSeenAt = 500L,
                ),
            ),
        )

        // All sources -> 3 unique movies (Movie 1 is deduplicated!)
        assertEquals(3, titleDao.observeActiveTitleCount(TitleKind.MOVIE.name, null).first())
        // Filter by local -> Movie 1 + Movie 3 (2); filter by webdav -> Movie 1 + Movie 2 (2)
        assertEquals(2, titleDao.observeActiveTitleCount(TitleKind.MOVIE.name, LocalVideoSource.ID).first())
        assertEquals(2, titleDao.observeActiveTitleCount(TitleKind.MOVIE.name, WebDavSource.ID).first())

        val countsBySrc = titleDao.observeActiveTitleCountsBySource(TitleKind.MOVIE.name).first()
            .associate { it.sourceId to it.itemCount }
        assertEquals(mapOf(LocalVideoSource.ID to 2, WebDavSource.ID to 2), countsBySrc)

        // Sort orders
        assertEquals(
            listOf("tmdb:movie:1", "tmdb:movie:3", "tmdb:movie:2"),
            titleDao.queryActiveTitlePageByRecent(TitleKind.MOVIE.name, null, 10, 0).map { it.titleKey },
        )
        assertEquals(
            listOf("tmdb:movie:2", "tmdb:movie:1", "tmdb:movie:3"),
            titleDao.queryActiveTitlePageByName(TitleKind.MOVIE.name, null, 10, 0).map { it.titleKey },
        )
        assertEquals(
            listOf("tmdb:movie:2", "tmdb:movie:1", "tmdb:movie:3"),
            titleDao.queryActiveTitlePageByYear(TitleKind.MOVIE.name, null, 10, 0).map { it.titleKey },
        )
        // Rating sort pushes voteCount < 20 ("tmdb:movie:2") to the end even though rating=9.5
        assertEquals(
            listOf("tmdb:movie:1", "tmdb:movie:3", "tmdb:movie:2"),
            titleDao.queryActiveTitlePageByRating(TitleKind.MOVIE.name, null, 10, 0).map { it.titleKey },
        )

        // Other videos count & query
        assertEquals(1, fileDao.observeOtherVideoCount(null).first())
        assertEquals(1, fileDao.observeOtherVideoCount(LocalVideoSource.ID).first())
        assertEquals(0, fileDao.observeOtherVideoCount(WebDavSource.ID).first())
        assertEquals("v:99", fileDao.queryOtherVideosPageByRecent(null, 10, 0).single().itemId)

        // updatePlaybackFacts writes real duration & height over filename guesses and skips no-op updates
        val changedRows = fileDao.updatePlaybackFacts(LocalVideoSource.ID, "v:1", durationMs = 9_312_000L, height = 2160)
        assertEquals(1, changedRows)
        val noOpRows = fileDao.updatePlaybackFacts(LocalVideoSource.ID, "v:1", durationMs = 9_312_000L, height = 2160)
        assertEquals("Unchanged playback facts must not trigger a redundant UPDATE", 0, noOpRows)
        val updated = fileDao.get(LocalVideoSource.ID, "v:1")!!
        assertEquals(9_312_000L, updated.durationMs)
        assertEquals(2160, updated.height)
        assertEquals("tmdb:movie:1", fileDao.getTitleKey(LocalVideoSource.ID, "v:1"))

        // Transactional TitlePrefsDao mutations preserve sibling preference columns
        val prefsDao = db.titlePrefs()
        prefsDao.setFavorite("tmdb:movie:1", 1000L)
        prefsDao.setPreferredFile("tmdb:movie:1", FileKeyCodec.encode(WebDavSource.ID, "/B.mkv"))
        prefsDao.setPreferredSourceId("tmdb:movie:1", WebDavSource.ID)
        prefsDao.setUpNextDismissedAt("tmdb:movie:1", 2000L)
        val savedPrefs = prefsDao.get("tmdb:movie:1")!!
        assertEquals(1000L, savedPrefs.favoriteAt)
        assertEquals(FileKeyCodec.encode(WebDavSource.ID, "/B.mkv"), savedPrefs.preferredFile)
        assertEquals(WebDavSource.ID, savedPrefs.preferredSourceId)
        assertEquals(2000L, savedPrefs.upNextDismissedAt)

        // observeForTitle returns only progress for files belonging to that titleKey
        progressDao.upsert(WatchProgress(LocalVideoSource.ID, "v:1", "B Film", 120_000L, 9_312_000L, 1000L))
        progressDao.upsert(WatchProgress(LocalVideoSource.ID, "v:3", "C Film", 120_000L, 6_000_000L, 2000L))
        val title1Progress = progressDao.observeForTitle("tmdb:movie:1").first()
        assertEquals(1, title1Progress.size)
        assertEquals("v:1", title1Progress.single().itemId)
    }

    @Test
    fun roomPagination_largeLibrary2500Titles_pagesCleanlyWithoutDuplicates() = runBlocking {
        val total = 2_500
        val titles = ArrayList<TitleEntity>(total)
        val files = ArrayList<LibraryFileEntity>(total)
        for (i in 1..total) {
            val key = "tmdb:movie:$i"
            titles += TitleEntity(
                titleKey = key,
                kind = TitleKind.MOVIE.name,
                title = "Movie $i",
                year = 2000 + (i % 26),
                rating = 7.0f + (i % 30) / 10f,
                voteCount = 100 + i,
                language = "zh-CN",
                provider = "tmdb",
                fetchedAt = i.toLong(),
                addedAt = i.toLong(),
                lastAddedAt = i.toLong(),
            )
            files += sampleMovieFile(WebDavSource.ID, "/Movies/m_$i.mkv", titleKey = key)
        }
        db.titles().upsertAll(titles)
        db.libraryFiles().upsertAll(files)

        assertEquals(total, db.titles().observeActiveTitleCount(TitleKind.MOVIE.name, null).first())

        val seen = LinkedHashSet<String>()
        var offset = 0
        val pageSize = 120
        while (true) {
            val page = db.titles().queryActiveTitlePageByRecent(TitleKind.MOVIE.name, null, pageSize, offset)
            if (page.isEmpty()) break
            for (row in page) {
                assertTrue("Duplicate titleKey ${row.titleKey} across pages", seen.add(row.titleKey))
            }
            offset += page.size
            if (page.size < pageSize) break
        }
        assertEquals(total, seen.size)
    }

    @Test
    fun offlinePreferredSource_switchesToOnlineCopy_andFallsBackOnlyWhenAllOffline() {
        val webdav4k = sampleMovieFile(WebDavSource.ID, "/Dune.4K.mkv", height = 2160)
        val local1080 = sampleMovieFile(LocalVideoSource.ID, "v:1", height = 1080)
        val moviePrefs = TitlePrefsEntity(
            titleKey = "tmdb:movie:438631",
            preferredFile = FileKeyCodec.encode(WebDavSource.ID, webdav4k.itemId),
        )
        val order = listOf(WebDavSource.ID, LocalVideoSource.ID)

        // Preferred WebDAV offline -> automatically switches to reachable Local copy, sorts reachable first
        val sorted = LibraryVersionSelector.sortVersions(listOf(webdav4k, local1080), order, setOf(WebDavSource.ID))
        assertEquals(local1080, sorted.first())
        assertEquals(
            local1080,
            LibraryVersionSelector.pickDefaultVersion(
                listOf(webdav4k, local1080), moviePrefs, emptyMap(), order, setOf(WebDavSource.ID),
            ),
        )
        // Both offline -> keeps preferred version so UI shows preferred and surfaces inline error on play
        assertEquals(
            webdav4k,
            LibraryVersionSelector.pickDefaultVersion(
                listOf(webdav4k, local1080), moviePrefs, emptyMap(), order, setOf(WebDavSource.ID, LocalVideoSource.ID),
            ),
        )

        // Series: preferred WebDAV offline -> switches effectivePreferredSourceId & episode file to online Local
        val epWebDav = sampleEpFile(WebDavSource.ID, "/Show/S01E01.4K.mkv", season = 1, episode = 1, height = 2160)
        val epLocal = sampleEpFile(LocalVideoSource.ID, "v:101", season = 1, episode = 1, height = 1080)
        val seriesPrefs = TitlePrefsEntity(titleKey = "tmdb:tv:100", preferredSourceId = WebDavSource.ID)
        val onlineFallback = LibrarySeriesResolver.resolve(
            files = listOf(epWebDav, epLocal),
            seasonsMeta = emptyList(),
            episodesMeta = emptyList(),
            prefs = seriesPrefs,
            progressByFile = emptyMap(),
            sourceOrder = order,
            unavailableSourceIds = setOf(WebDavSource.ID),
        )
        assertEquals(LocalVideoSource.ID, onlineFallback.effectivePreferredSourceId)
        assertEquals(LocalVideoSource.ID, onlineFallback.season(1)!!.episodes.single().file.sourceId)

        // All series sources offline -> keeps preferred source
        val allOffline = LibrarySeriesResolver.resolve(
            files = listOf(epWebDav, epLocal),
            seasonsMeta = emptyList(),
            episodesMeta = emptyList(),
            prefs = seriesPrefs,
            progressByFile = emptyMap(),
            sourceOrder = order,
            unavailableSourceIds = setOf(WebDavSource.ID, LocalVideoSource.ID),
        )
        assertEquals(WebDavSource.ID, allOffline.effectivePreferredSourceId)
        assertEquals(WebDavSource.ID, allOffline.season(1)!!.episodes.single().file.sourceId)
    }

    @Test
    fun seriesResolver_unnumberedFiles_occupyDistinctSlotsSortedByFileName() {
        val ep1 = sampleEpFile(LocalVideoSource.ID, "v:1", season = 1, episode = 1)
        val unnumB = sampleEpFile(LocalVideoSource.ID, "v:2", season = 1, episode = 0).copy(
            episode = null,
            fileName = "Extra_B.mkv",
            parsedTitle = "Extra B",
        )
        val unnumA = sampleEpFile(LocalVideoSource.ID, "v:3", season = 1, episode = 0).copy(
            episode = null,
            fileName = "Extra_A.mkv",
            parsedTitle = "Extra A",
        )
        val resolved = LibrarySeriesResolver.resolve(
            files = listOf(unnumB, ep1, unnumA),
            seasonsMeta = emptyList(),
            episodesMeta = emptyList(),
            prefs = null,
            progressByFile = emptyMap(),
            sourceOrder = listOf(LocalVideoSource.ID),
        )
        val eps = resolved.season(1)!!.episodes
        assertEquals(3, eps.size)
        assertEquals("v:1", eps[0].file.itemId)
        assertEquals("v:3", eps[1].file.itemId)
        assertEquals("v:2", eps[2].file.itemId)
        assertEquals(3, eps.map { it.stableKey }.distinct().size)
    }

    @Test
    fun webDavProbe_hangingServerFailsFastWithSourceUnavailable_notSilentCancellation() = runBlocking {
        val server = MockWebServer()
        server.enqueue(MockResponse().setSocketPolicy(SocketPolicy.NO_RESPONSE))
        server.start()
        try {
            val base = server.url("").toString().trimEnd('/')
            val src = WebDavSource(WebDav.Server(base, "u", "p", "Test NAS"))
            val startMs = System.currentTimeMillis()
            try {
                resolveLibraryPlaybackInfo(
                    src = src,
                    itemId = "/Movies/Dune.mkv",
                    fallbackTitle = "Dune",
                    startMs = 0L,
                    shouldProbeWebDav = true,
                    probeTimeoutMs = 400L,
                )
                fail("Expected SourceUnavailableException on hanging WebDAV probe")
            } catch (e: SourceUnavailableException) {
                val elapsedMs = System.currentTimeMillis() - startMs
                assertTrue("Probe must fail fast (<= 3000 ms), took ${elapsedMs} ms", elapsedMs <= 3_000L)
            }
        } finally {
            runCatching { server.shutdown() }
        }
    }

    @Test
    fun boundedLiveRefresh_20000RowsContinuousWrites_staysBoundedAndRespectsRayHover() = runBlocking {
        val total = 20_000
        val chunkSize = 1_000
        for (start in 1..total step chunkSize) {
            val end = minOf(total, start + chunkSize - 1)
            val tChunk = ArrayList<TitleEntity>(end - start + 1)
            val fChunk = ArrayList<LibraryFileEntity>(end - start + 1)
            for (i in start..end) {
                val key = "tmdb:movie:$i"
                tChunk += TitleEntity(
                    titleKey = key,
                    kind = TitleKind.MOVIE.name,
                    title = "Film $i",
                    year = 2000 + (i % 25),
                    rating = 7.5f,
                    voteCount = 100,
                    posterUrl = null,
                    language = "zh-CN",
                    provider = "tmdb",
                    fetchedAt = i.toLong(),
                    addedAt = i.toLong(),
                    lastAddedAt = i.toLong(),
                )
                fChunk += sampleMovieFile(WebDavSource.ID, "/M/f_$i.mkv", titleKey = key)
            }
            db.titles().upsertAll(tChunk)
            db.libraryFiles().upsertAll(fChunk)
        }

        // Simulate user scrolled deep to index 12,000 (having paginated 12,120 items)
        val controller = RayBufferedGridController<LibraryTitleCardRow> { it.titleKey }
        val initialLoaded = db.titles().queryActiveTitlePageByRecent(TitleKind.MOVIE.name, null, 240, 0)
        controller.reset(initialLoaded)

        // Hover on a row: continuous background writes arrive (new head rows + poster update on existing row)
        controller.onHoverChanged(true)
        val targetExistingKey = controller.displayed[5].titleKey
        var maxRowsQueriedInAnyRefresh = 0
        for (round in 1..10) {
            val newId = total + round
            val newKey = "tmdb:movie:$newId"
            db.titles().upsert(
                TitleEntity(
                    titleKey = newKey,
                    kind = TitleKind.MOVIE.name,
                    title = "New Film $round",
                    year = 2026,
                    language = "zh-CN",
                    provider = "tmdb",
                    fetchedAt = 100_000L + round,
                    addedAt = 100_000L + round,
                    lastAddedAt = 100_000L + round,
                ),
            )
            db.libraryFiles().upsert(sampleMovieFile(WebDavSource.ID, "/M/new_$round.mkv", titleKey = newKey))
            if (round == 3) {
                val cur = db.titles().get(targetExistingKey)!!
                db.titles().upsert(cur.copy(posterUrl = "/updated-poster.jpg"))
            }

            // Compute bounded refresh windows at deep scroll offset 12,000
            val windows = LibraryGridWindowMerger.computeRefreshWindows(
                firstVisibleIndex = 12_000,
                loadedCount = 12_120,
                includeHead = true,
            )
            var rowsThisRefresh = 0
            var headSlice: List<LibraryTitleCardRow> = emptyList()
            val visibleSlice = ArrayList<LibraryTitleCardRow>()
            for (win in windows) {
                val slice = db.titles().queryActiveTitlePageByRecent(
                    TitleKind.MOVIE.name,
                    null,
                    limit = win.last - win.first + 1,
                    offset = win.first,
                )
                rowsThisRefresh += slice.size
                if (win.first == 0) headSlice = slice else visibleSlice += slice
            }
            maxRowsQueriedInAnyRefresh = maxOf(maxRowsQueriedInAnyRefresh, rowsThisRefresh)

            controller.applyLiveRefresh(headSlice, visibleSlice)
            // While hovered, card at index 5 must NOT move even though 1..10 new items arrived!
            assertEquals(targetExistingKey, controller.displayed[5].titleKey)
            if (round >= 3) {
                // In-place poster arrival updates immediately without shifting index!
                assertEquals("/updated-poster.jpg", controller.displayed[5].posterUrl)
            }
            assertTrue(controller.hasPendingBuffer())
        }

        // Strict upper bound: NEVER reloads full 12,120 or 20,000 items during continuous writes
        assertTrue(
            "Live refresh must stay strictly bounded (<= 120 rows), saw $maxRowsQueriedInAnyRefresh",
            maxRowsQueriedInAnyRefresh <= LibraryGridWindowMerger.HEAD_REFRESH_LIMIT + LibraryGridWindowMerger.VISIBLE_WINDOW_SIZE,
        )

        // Ray leaves -> flushPending prepends all 10 new items strictly at index 0 in one shot
        controller.onHoverChanged(false)
        val afterFlush = controller.flushPending()
        assertFalse(controller.hasPendingBuffer())
        assertEquals("tmdb:movie:${total + 10}", afterFlush[0].titleKey)
        assertEquals(targetExistingKey, afterFlush[15].titleKey)
    }

    @Test
    fun rayBufferedController_scrolledDownNotHovered_buffersHeadPrependsUntilBackAtTop() {
        val controller = RayBufferedGridController<LibraryTitleCardRow> { it.titleKey }
        val initial = (1..30).map { i ->
            LibraryTitleCardRow("tmdb:movie:$i", TitleKind.MOVIE.name, "Film $i", 2020, 8.0f, 100, null, i.toLong())
        }
        controller.reset(initial)

        // User is NOT hovering, but scrolled away from the top -> already-seen cards MUST NOT jump
        controller.onHoverChanged(false)
        controller.onScrollTopChanged(false)
        val newHead = listOf(
            LibraryTitleCardRow("tmdb:movie:999", TitleKind.MOVIE.name, "Brand New", 2026, 9.0f, 50, null, 999L),
        )
        val updatedExisting = listOf(
            initial[10].copy(posterUrl = "/updated.jpg"),
        )
        val whileScrolled = controller.applyLiveRefresh(newHead, updatedExisting)
        assertEquals(30, whileScrolled.size)
        assertEquals("tmdb:movie:1", whileScrolled[0].titleKey)
        assertEquals("/updated.jpg", whileScrolled[10].posterUrl)
        assertTrue(controller.hasPendingBuffer())
        assertEquals(1, controller.bufferedCount)

        // Still scrolled down -> flushPending is a no-op
        assertEquals(30, controller.flushPending().size)

        // User scrolls back to top -> buffered card prepends cleanly at index 0
        controller.onScrollTopChanged(true)
        val afterTop = controller.flushPending()
        assertFalse(controller.hasPendingBuffer())
        assertEquals(31, afterTop.size)
        assertEquals("tmdb:movie:999", afterTop[0].titleKey)
        assertEquals("tmdb:movie:1", afterTop[1].titleKey)
    }

    @OptIn(ExperimentalCoroutinesApi::class)
    @Test
    fun paginatedFeed_liveWriteAfterInitialZeroCount_keepsHasMoreTrueAndLoadsNextPages() = runTest {
        val backing = MutableList(250) { i ->
            LibraryTitleCardRow("tmdb:movie:${i + 1}", TitleKind.MOVIE.name, "Film ${i + 1}", 2024, 8.0f, 100, null, (250 - i).toLong())
        }
        val countFlow = MutableStateFlow(0)
        val feed = LibraryPaginatedFeed(
            pageSize = 120,
            includeHeadOnRefresh = true,
            keyOf = { it.titleKey },
            loadPage = { limit, offset ->
                val end = minOf(backing.size, offset + limit)
                if (offset >= backing.size) emptyList() else backing.subList(offset, end).toList()
            },
            findExistingKeys = { keys ->
                val active = backing.mapTo(HashSet()) { it.titleKey }
                keys.filterTo(HashSet()) { it in active }
            },
            throttleMs = 1_000L,
            clockMs = { testScheduler.currentTime },
        )

        val job = launch { feed.run(countFlow) }
        runCurrent()
        assertTrue(feed.state.value.loadedOnce)
        assertEquals(120, feed.state.value.items.size)

        // Emit real count then simulate live scan write while feed already started with frame-0 count=0
        countFlow.value = 250
        runCurrent()
        backing.add(
            0,
            LibraryTitleCardRow("tmdb:movie:999", TitleKind.MOVIE.name, "New Live", 2026, 9.0f, 200, null, 999L),
        )
        countFlow.value = 251
        advanceTimeBy(1_050L)
        runCurrent()

        // Must NOT freeze hasMore=false after live refresh!
        assertTrue("hasMore must remain true when loaded (${feed.state.value.items.size}) < 251", feed.state.value.hasMore)
        assertEquals(121, feed.state.value.items.size)
        assertEquals("tmdb:movie:999", feed.state.value.items[0].titleKey)

        // Load page 2 & page 3 cleanly
        feed.loadMore()
        assertEquals(241, feed.state.value.items.size)
        assertTrue(feed.state.value.hasMore)

        feed.loadMore()
        assertEquals(251, feed.state.value.items.size)
        assertFalse(feed.state.value.hasMore)

        job.cancel()
    }

    @OptIn(ExperimentalCoroutinesApi::class)
    @Test
    fun paginatedFeed_continuousWrites_trueThrottleRefreshesPeriodicallyWithoutStarvation() = runTest {
        val backing = mutableListOf(
            LibraryTitleCardRow("tmdb:movie:0", TitleKind.MOVIE.name, "Seed", 2024, 8.0f, 100, null, 1L),
        )
        val countFlow = MutableStateFlow(1)
        val refreshTimestamps = mutableListOf<Long>()
        val loadCalls = AtomicInteger(0)

        val feed = LibraryPaginatedFeed(
            pageSize = 120,
            includeHeadOnRefresh = true,
            keyOf = { it.titleKey },
            loadPage = { limit, offset ->
                val callIdx = loadCalls.incrementAndGet()
                if (callIdx > 1) refreshTimestamps += testScheduler.currentTime
                val end = minOf(backing.size, offset + limit)
                if (offset >= backing.size) emptyList() else backing.subList(offset, end).toList()
            },
            throttleMs = 1_000L,
            clockMs = { testScheduler.currentTime },
        )

        val job = launch { feed.run(countFlow) }
        runCurrent()
        assertEquals(1, feed.state.value.items.size)

        // Continuous writes every 100ms for 2.6 seconds (debounce would starve to 0 refreshes!)
        for (i in 1..26) {
            advanceTimeBy(100L)
            backing.add(
                0,
                LibraryTitleCardRow("tmdb:movie:$i", TitleKind.MOVIE.name, "Burst $i", 2026, 8.0f, 10, null, 100L + i),
            )
            countFlow.value = backing.size
            runCurrent()
        }
        // Let any trailing throttled tick flush
        advanceTimeBy(1_050L)
        runCurrent()

        assertTrue(
            "True throttle must execute >= 2 refreshes during a 2.6s write burst (got ${refreshTimestamps.size}: $refreshTimestamps)",
            refreshTimestamps.size >= 2,
        )
        for (idx in 1 until refreshTimestamps.size) {
            val gap = refreshTimestamps[idx] - refreshTimestamps[idx - 1]
            assertTrue("Consecutive live refreshes must stay >= 1000ms apart (gap=$gap)", gap >= 1_000L)
        }
        assertEquals(backing.size, feed.state.value.items.size)

        job.cancel()
    }

    @OptIn(ExperimentalCoroutinesApi::class)
    @Test
    fun paginatedFeed_initialLoadNotCancelledByCountEmissions_andFailureIsRetryable() = runTest {
        val countFlow = MutableStateFlow(0)
        var failInitial = true
        val feed = LibraryPaginatedFeed(
            pageSize = 120,
            includeHeadOnRefresh = true,
            keyOf = { it.titleKey },
            loadPage = { _, _ ->
                // Slow initial load while Room emits count updates mid-flight
                delay(300L)
                if (failInitial) throw IOException("simulated read failure")
                listOf(LibraryTitleCardRow("tmdb:movie:1", TitleKind.MOVIE.name, "Recovered", 2025, 8.2f, 50, null, 10L))
            },
            throttleMs = 1_000L,
            clockMs = { testScheduler.currentTime },
        )

        // Attempt 1: initial load fails despite mid-flight count bursts -> loadedOnce MUST become true with loadError
        val job1 = launch { feed.run(countFlow) }
        runCurrent()
        for (c in 1..5) {
            advanceTimeBy(40L)
            countFlow.value = c
            runCurrent()
        }
        advanceTimeBy(200L)
        runCurrent()
        assertTrue("Initial load must not be cancelled into permanent skeleton", feed.state.value.loadedOnce)
        assertNotNull("Failed initial load must expose retryable loadError", feed.state.value.loadError)
        job1.cancel()

        // Attempt 2: retry succeeds even while countFlow emits during the 300ms initial load
        failInitial = false
        val feedRetry = LibraryPaginatedFeed(
            pageSize = 120,
            includeHeadOnRefresh = true,
            keyOf = { it.titleKey },
            loadPage = { _, _ ->
                delay(300L)
                listOf(LibraryTitleCardRow("tmdb:movie:1", TitleKind.MOVIE.name, "Recovered", 2025, 8.2f, 50, null, 10L))
            },
            throttleMs = 1_000L,
            clockMs = { testScheduler.currentTime },
        )
        val job2 = launch { feedRetry.run(countFlow) }
        runCurrent()
        countFlow.value = 6
        advanceTimeBy(100L)
        countFlow.value = 7
        advanceTimeBy(250L)
        runCurrent()
        assertTrue(feedRetry.state.value.loadedOnce)
        assertNull(feedRetry.state.value.loadError)
        assertEquals(1, feedRetry.state.value.items.size)
        assertEquals("Recovered", feedRetry.state.value.items[0].title)
        job2.cancel()
    }

    @Test
    fun versionCarryFooterStrings_singlePercentNoLiteralDoublePercent() {
        val generic = app.getString(R.string.lib_detail_version_carry_footer_generic)
        assertTrue("Generic footer must display single 2%: $generic", generic.contains("2%"))
        assertFalse("Generic footer must not display literal 2%%: $generic", generic.contains("%%"))

        val withTime = app.getString(R.string.lib_detail_version_carry_footer_at, "1:04:12")
        assertTrue("Timed footer must display single 2%: $withTime", withTime.contains("2%"))
        assertTrue("Timed footer must format timestamp: $withTime", withTime.contains("1:04:12"))
        assertFalse("Timed footer must not display literal 2%%: $withTime", withTime.contains("%%"))
    }

    @OptIn(ExperimentalCoroutinesApi::class)
    @Test
    fun paginatedFeed_sameCountKeyMigrationAndPosterUpdate_replacesOldCardAndDefersWhileHovered() = runTest {
        val backing = mutableListOf(
            LibraryTitleCardRow("file:webdav:/M/Dune.mkv", TitleKind.MOVIE.name, "Dune", 2021, null, null, null, 300L),
            LibraryTitleCardRow("tmdb:movie:2", TitleKind.MOVIE.name, "Film 2", 2022, 8.0f, 100, null, 200L),
            LibraryTitleCardRow("tmdb:movie:3", TitleKind.MOVIE.name, "Film 3", 2023, 7.5f, 100, null, 100L),
        )
        val countFlow = MutableSharedFlow<Int>(replay = 1)
        countFlow.tryEmit(3)

        val feed = LibraryPaginatedFeed(
            pageSize = 120,
            includeHeadOnRefresh = true,
            keyOf = { it.titleKey },
            loadPage = { limit, offset ->
                val end = minOf(backing.size, offset + limit)
                if (offset >= backing.size) emptyList() else backing.subList(offset, end).toList()
            },
            findExistingKeys = { keys ->
                val active = backing.mapTo(HashSet()) { it.titleKey }
                keys.filterTo(HashSet()) { it in active }
            },
            throttleMs = 1_000L,
            clockMs = { testScheduler.currentTime },
        )

        val job = launch { feed.run(countFlow) }
        runCurrent()
        assertEquals(listOf("file:webdav:/M/Dune.mkv", "tmdb:movie:2", "tmdb:movie:3"), feed.state.value.items.map { it.titleKey })

        // 1. While hovering (§3.11.4): TMDB backfill migrates `file:...` -> `tmdb:movie:438631` + poster,
        //    totalCount stays 3 -> Room re-emits 3 -> structural replacement MUST defer while hovered!
        feed.updateHoverAndScroll(hovered = true, atTop = true)
        backing[0] = LibraryTitleCardRow("tmdb:movie:438631", TitleKind.MOVIE.name, "沙丘", 2021, 8.1f, 12_000, "/dune.jpg", 300L)
        countFlow.emit(3)
        advanceTimeBy(1_050L)
        runCurrent()

        assertTrue("Hovered grid must defer key replacement until ray leaves", feed.hasPendingBuffer())
        assertEquals(
            "Old card must stay stationary under hovering ray",
            listOf("file:webdav:/M/Dune.mkv", "tmdb:movie:2", "tmdb:movie:3"),
            feed.state.value.items.map { it.titleKey },
        )

        // Ray leaves -> flushPending commits key replacement atomically: new card in, old card gone!
        feed.updateHoverAndScroll(hovered = false, atTop = true)
        feed.flushPendingIfEligible()
        assertFalse(feed.hasPendingBuffer())
        assertEquals(listOf("tmdb:movie:438631", "tmdb:movie:2", "tmdb:movie:3"), feed.state.value.items.map { it.titleKey })
        assertEquals("/dune.jpg", feed.state.value.items[0].posterUrl)
        assertEquals("沙丘", feed.state.value.items[0].title)

        // 2. When NOT hovering: same-count key migration + poster update on another card applies after throttle
        backing[1] = LibraryTitleCardRow("tmdb:movie:999", TitleKind.MOVIE.name, "新识别片", 2022, 8.4f, 500, "/999.jpg", 200L)
        backing[2] = backing[2].copy(posterUrl = "/updated-3.jpg")
        countFlow.emit(3)
        advanceTimeBy(1_050L)
        runCurrent()

        assertEquals(listOf("tmdb:movie:438631", "tmdb:movie:999", "tmdb:movie:3"), feed.state.value.items.map { it.titleKey })
        assertEquals("/999.jpg", feed.state.value.items[1].posterUrl)
        assertEquals("/updated-3.jpg", feed.state.value.items[2].posterUrl)
        assertFalse("Old migrated key must be gone", feed.state.value.items.any { it.titleKey == "tmdb:movie:2" })

        job.cancel()
    }

    @Test
    fun paginatedFeed_realRoomSameCountKeyMigration_replacesStaleCardAfterThrottle() = runBlocking {
        val oldKey = "file:webdav:/Movies/Dune.mkv"
        val newKey = "tmdb:movie:438631"
        db.titles().upsertAll(
            listOf(
                TitleEntity(titleKey = oldKey, kind = TitleKind.MOVIE.name, title = "Dune", year = 2021, language = "zh-CN", provider = "filename", fetchedAt = 100L, addedAt = 100L, lastAddedAt = 200L),
                TitleEntity(titleKey = "tmdb:movie:2", kind = TitleKind.MOVIE.name, title = "Film 2", year = 2022, language = "zh-CN", provider = "tmdb", fetchedAt = 100L, addedAt = 100L, lastAddedAt = 100L),
            ),
        )
        db.libraryFiles().upsertAll(
            listOf(
                sampleMovieFile(WebDavSource.ID, "/Movies/Dune.mkv", titleKey = oldKey),
                sampleMovieFile(WebDavSource.ID, "/Movies/Film2.mkv", titleKey = "tmdb:movie:2"),
            ),
        )

        val feed = LibraryPaginatedFeed(
            pageSize = 120,
            includeHeadOnRefresh = true,
            keyOf = { it.titleKey },
            loadPage = { limit, offset ->
                db.titles().queryActiveTitlePageByRecent(TitleKind.MOVIE.name, null, limit, offset)
            },
            findExistingKeys = { keys ->
                db.titles().listExistingActiveTitleKeys(TitleKind.MOVIE.name, null, keys.toList()).toSet()
            },
            throttleMs = 50L,
        )

        val job = launch { feed.run(db.titles().observeActiveTitleCount(TitleKind.MOVIE.name, null)) }
        try {
            // Wait for initial Room load
            var waited = 0
            while (!feed.state.value.loadedOnce && waited < 40) {
                delay(25L)
                waited++
            }
            assertEquals(listOf(oldKey, "tmdb:movie:2"), feed.state.value.items.map { it.titleKey })

            // Simulate TMDB backfill migrating `file:...` -> `tmdb:movie:438631` (total count stays 2 -> 2!)
            db.titles().upsert(
                TitleEntity(titleKey = newKey, kind = TitleKind.MOVIE.name, title = "沙丘", year = 2021, posterUrl = "/dune.jpg", language = "zh-CN", provider = "tmdb", fetchedAt = 300L, addedAt = 100L, lastAddedAt = 200L),
            )
            db.libraryFiles().upsert(sampleMovieFile(WebDavSource.ID, "/Movies/Dune.mkv", titleKey = newKey))
            db.titles().deleteOrphanTitlesOlderThan(Long.MAX_VALUE)

            // Wait for Room invalidation + throttle window -> wall must drop oldKey and show newKey with poster
            waited = 0
            while (feed.state.value.items.none { it.titleKey == newKey } && waited < 60) {
                delay(25L)
                waited++
            }
            val keys = feed.state.value.items.map { it.titleKey }
            assertTrue("New TMDB card must replace old file card: $keys", newKey in keys)
            assertFalse("Stale file:... card must disappear: $keys", oldKey in keys)
            assertEquals("/dune.jpg", feed.state.value.items.first { it.titleKey == newKey }.posterUrl)
        } finally {
            job.cancel()
        }
    }

    @OptIn(ExperimentalCoroutinesApi::class)
    @Test
    fun paginatedFeed_nonRecentSortDuplicatePageShift_advancesOffsetAndCapsInfiniteDuplicates() = runTest {
        // 1. NAME sort (includeHeadOnRefresh = false): concurrent insert shifts entire page 1 into duplicates
        val backing = MutableList(200) { i ->
            val idx = (i + 1).toString().padStart(3, '0')
            LibraryTitleCardRow("tmdb:movie:B$idx", TitleKind.MOVIE.name, "B$idx", 2024, 8.0f, 100, null, 100L)
        }
        val countFlow = MutableStateFlow(200)
        val queriedOffsets = mutableListOf<Int>()

        val feed = LibraryPaginatedFeed(
            pageSize = 50,
            includeHeadOnRefresh = false,
            keyOf = { it.titleKey },
            loadPage = { limit, offset ->
                queriedOffsets += offset
                val end = minOf(backing.size, offset + limit)
                if (offset >= backing.size) emptyList() else backing.subList(offset, end).toList()
            },
            throttleMs = 1_000L,
            clockMs = { testScheduler.currentTime },
        )

        val job = launch { feed.run(countFlow) }
        runCurrent()
        assertEquals(50, feed.state.value.items.size)
        assertEquals(listOf(0), queriedOffsets)

        // Insert 50 items sorted BEFORE B001 -> offset 50..99 now returns B001..B050 (100% already loaded!)
        val insertedAhead = (1..50).map { i ->
            val idx = i.toString().padStart(3, '0')
            LibraryTitleCardRow("tmdb:movie:A$idx", TitleKind.MOVIE.name, "A$idx", 2024, 8.0f, 100, null, 200L)
        }
        backing.addAll(0, insertedAhead)
        countFlow.value = backing.size
        runCurrent()

        // loadMore() MUST detect duplicate page at offset 50, advance to offset 100, and append B051..B100!
        feed.loadMore()
        assertEquals(listOf(0, 50, 100), queriedOffsets)
        assertEquals(100, feed.state.value.items.size)
        assertTrue(feed.state.value.items.any { it.titleKey == "tmdb:movie:B051" })
        assertTrue(feed.state.value.items.any { it.titleKey == "tmdb:movie:B100" })
        assertTrue(feed.state.value.hasMore)
        job.cancel()

        // 2. Pathological endless duplicates: MUST stop at maxDuplicateSkipPages cap without infinite spinning
        val alwaysDuplicatePage = (1..50).map { i ->
            LibraryTitleCardRow("tmdb:movie:DUP$i", TitleKind.MOVIE.name, "Dup $i", 2024, 8.0f, 100, null, 100L)
        }
        val dupCalls = AtomicInteger(0)
        val capCountFlow = MutableStateFlow(10_000)
        val cappedFeed = LibraryPaginatedFeed(
            pageSize = 50,
            includeHeadOnRefresh = false,
            keyOf = { it.titleKey },
            loadPage = { _, _ ->
                dupCalls.incrementAndGet()
                alwaysDuplicatePage
            },
            throttleMs = 1_000L,
            clockMs = { testScheduler.currentTime },
            maxDuplicateSkipPages = 4,
        )
        val job2 = launch { cappedFeed.run(capCountFlow) }
        runCurrent()
        assertEquals(1, dupCalls.get())

        cappedFeed.loadMore()
        assertEquals("loadMore must stop after maxDuplicateSkipPages (4) duplicate pages", 1 + 4, dupCalls.get())
        assertFalse("hasMore must flip false after hitting duplicate-skip cap to prevent spin", cappedFeed.state.value.hasMore)

        // Calling loadMore() again is a no-op (zero spin)
        cappedFeed.loadMore()
        assertEquals(5, dupCalls.get())
        job2.cancel()
    }

    @Test
    fun daoBatchExistenceQueries_returnOnlyActiveMatchingTitleAndOtherKeys() = runBlocking {
        db.titles().upsertAll(
            listOf(
                TitleEntity(titleKey = "tmdb:movie:1", kind = TitleKind.MOVIE.name, title = "M1", year = 2020, language = "zh-CN", provider = "tmdb", fetchedAt = 1L, addedAt = 1L, lastAddedAt = 1L),
                TitleEntity(titleKey = "tmdb:movie:2", kind = TitleKind.MOVIE.name, title = "M2", year = 2021, language = "zh-CN", provider = "tmdb", fetchedAt = 1L, addedAt = 1L, lastAddedAt = 1L),
                TitleEntity(titleKey = "tmdb:movie:missing", kind = TitleKind.MOVIE.name, title = "Missing", year = 2022, language = "zh-CN", provider = "tmdb", fetchedAt = 1L, addedAt = 1L, lastAddedAt = 1L),
            ),
        )
        db.libraryFiles().upsertAll(
            listOf(
                sampleMovieFile(LocalVideoSource.ID, "v:1", titleKey = "tmdb:movie:1"),
                sampleMovieFile(WebDavSource.ID, "/M/2.mkv", titleKey = "tmdb:movie:2"),
                sampleMovieFile(WebDavSource.ID, "/M/gone.mkv", titleKey = "tmdb:movie:missing").copy(missingSince = 500L),
                // Other videos (titleKey == null)
                sampleMovieFile(LocalVideoSource.ID, "v:other1").copy(titleKey = null, matchState = MatchState.OTHER.name, guessKind = GuessKind.OTHER.name),
                sampleMovieFile(WebDavSource.ID, "/Clips/other2.mp4").copy(titleKey = null, matchState = MatchState.OTHER.name, guessKind = GuessKind.OTHER.name, missingSince = 500L),
            ),
        )

        val allExisting = db.titles().listExistingActiveTitleKeys(
            TitleKind.MOVIE.name,
            null,
            listOf("tmdb:movie:1", "tmdb:movie:2", "tmdb:movie:missing", "file:deleted"),
        ).toSet()
        assertEquals(setOf("tmdb:movie:1", "tmdb:movie:2"), allExisting)

        val localOnly = db.titles().listExistingActiveTitleKeys(
            TitleKind.MOVIE.name,
            LocalVideoSource.ID,
            listOf("tmdb:movie:1", "tmdb:movie:2"),
        ).toSet()
        assertEquals(setOf("tmdb:movie:1"), localOnly)

        val existingOthers = db.libraryFiles().listExistingOtherVideoKeys(
            null,
            listOf("v:other1", "/Clips/other2.mp4", "v:deleted"),
        )
        assertEquals(listOf(SourceItemKey(LocalVideoSource.ID, "v:other1")), existingOthers)
    }

    @OptIn(ExperimentalCoroutinesApi::class)
    @Test
    fun paginatedFeed_midScrollInPlaceKeyMigration_appliesImmediatelyWhenNotHoveredAndDefersWhenHovered() = runTest {
        val backing = MutableList(300) { i ->
            LibraryTitleCardRow(
                titleKey = if (i == 105) "file:local:mid" else "tmdb:movie:${i + 1}",
                kind = TitleKind.MOVIE.name,
                title = if (i == 105) "旧中段片" else "电影 ${i + 1}",
                year = 2024,
                rating = 8.0f,
                voteCount = 100,
                posterUrl = null,
                lastAddedAt = (1000 - i).toLong(),
            )
        }
        val countFlow = MutableSharedFlow<Int>(replay = 1)
        countFlow.tryEmit(300)
        var firstVisible = 100

        val feed = LibraryPaginatedFeed(
            pageSize = 120,
            includeHeadOnRefresh = true,
            keyOf = { it.titleKey },
            loadPage = { limit, offset ->
                val end = minOf(backing.size, offset + limit)
                if (offset >= backing.size) emptyList() else backing.subList(offset, end).toList()
            },
            findExistingKeys = { keys ->
                val active = backing.mapTo(HashSet()) { it.titleKey }
                keys.filterTo(HashSet()) { it in active }
            },
            firstVisibleIndexProvider = { firstVisible },
            throttleMs = 1_000L,
            clockMs = { testScheduler.currentTime },
        )

        val job = launch { feed.run(countFlow) }
        runCurrent()
        // Scrolled to middle (not at top), NOT hovering
        feed.updateHoverAndScroll(hovered = false, atTop = false)

        // 1. Key migrates at index 105 while scrolled to middle & NOT hovered -> MUST swap immediately (zero shift!)
        backing[105] = backing[105].copy(titleKey = "tmdb:movie:999999", title = "新中段片", posterUrl = "/mid.jpg")
        countFlow.emit(300)
        advanceTimeBy(1_050L)
        runCurrent()

        assertEquals("tmdb:movie:999999", feed.state.value.items[105].titleKey)
        assertEquals("新中段片", feed.state.value.items[105].title)
        assertFalse(feed.state.value.items.any { it.titleKey == "file:local:mid" })

        // 2. While HOVERING at middle: key migration at index 106 MUST defer until ray leaves, then flush even while still scrolled!
        feed.updateHoverAndScroll(hovered = true, atTop = false)
        backing[106] = backing[106].copy(titleKey = "tmdb:movie:888888", title = "悬停中段新片")
        countFlow.emit(300)
        advanceTimeBy(1_050L)
        runCurrent()

        assertEquals("tmdb:movie:107", feed.state.value.items[106].titleKey)
        assertFalse(feed.hasFlushablePending())

        // Ray leaves (still scrolled mid-page, atTop == false) -> non-shifting replacement becomes flushable immediately!
        feed.updateHoverAndScroll(hovered = false, atTop = false)
        assertTrue(feed.hasFlushablePending())
        feed.flushPendingIfEligible()
        assertEquals("tmdb:movie:888888", feed.state.value.items[106].titleKey)
        assertEquals("悬停中段新片", feed.state.value.items[106].title)

        job.cancel()
    }

    /** P6 R2 residual #2: Series Detail judges episode watched/resumable state by the single latest WatchProgress across ALL versions of that episode slot. */
    @Test
    fun seriesResolver_usesLatestProgressAcrossAllVersionsForWatchedAndResumableState() {
        val localEp1 = sampleEpFile(LocalVideoSource.ID, "ep1_local", season = 1, episode = 1, height = 2160)
        val webdavEp1 = sampleEpFile(WebDavSource.ID, "ep1_wd", season = 1, episode = 1, height = 1080)
        val localEp2 = sampleEpFile(LocalVideoSource.ID, "ep2_local", season = 1, episode = 2, height = 1080)
        val sourceOrder = listOf(LocalVideoSource.ID, WebDavSource.ID)

        // Case 1: chosen (local) has older resumable (t=100), alternate (webdav) has newer watched (t=200) -> MUST be watched!
        val watchedByAlt = LibrarySeriesResolver.resolve(
            files = listOf(localEp1, webdavEp1, localEp2),
            seasonsMeta = emptyList(),
            episodesMeta = emptyList(),
            progressByFile = mapOf(
                (LocalVideoSource.ID to "ep1_local") to WatchProgress(LocalVideoSource.ID, "ep1_local", "S01E01", 600_000L, 2_700_000L, 100L),
                (WebDavSource.ID to "ep1_wd") to WatchProgress(WebDavSource.ID, "ep1_wd", "S01E01", 2_700_000L, 2_700_000L, 200L),
            ),
            prefs = null,
            sourceOrder = sourceOrder,
            unavailableSourceIds = emptySet(),
        )
        val ep1Watched = watchedByAlt.seasons.single().episodes.first { it.episodeNumber == 1 }
        assertTrue("Newer watched alternate version must mark episode watched", ep1Watched.isWatched)
        assertFalse(ep1Watched.isResumable)
        assertEquals(2, watchedByAlt.primaryTarget?.episode?.episodeNumber)

        // Case 2: chosen (local) has older watched (t=100), alternate (webdav) has newer resumable (t=200) -> MUST be unwatched/resumable!
        val rewatchedByAlt = LibrarySeriesResolver.resolve(
            files = listOf(localEp1, webdavEp1, localEp2),
            seasonsMeta = emptyList(),
            episodesMeta = emptyList(),
            progressByFile = mapOf(
                (LocalVideoSource.ID to "ep1_local") to WatchProgress(LocalVideoSource.ID, "ep1_local", "S01E01", 2_700_000L, 2_700_000L, 100L),
                (WebDavSource.ID to "ep1_wd") to WatchProgress(WebDavSource.ID, "ep1_wd", "S01E01", 600_000L, 2_700_000L, 200L),
            ),
            prefs = null,
            sourceOrder = sourceOrder,
            unavailableSourceIds = emptySet(),
        )
        val ep1Resumable = rewatchedByAlt.seasons.single().episodes.first { it.episodeNumber == 1 }
        assertFalse("Newer resumable alternate version must override older watched state", ep1Resumable.isWatched)
        assertTrue(ep1Resumable.isResumable)
        assertEquals(600_000L, ep1Resumable.progress?.positionMs)
        assertEquals(1, rewatchedByAlt.primaryTarget?.episode?.episodeNumber)

        // Case 3: tie on updatedAt (both t=100) between watched and resumable -> watched wins (matching Home SQL).
        val tied = LibrarySeriesResolver.resolve(
            files = listOf(localEp1, webdavEp1, localEp2),
            seasonsMeta = emptyList(),
            episodesMeta = emptyList(),
            progressByFile = mapOf(
                (LocalVideoSource.ID to "ep1_local") to WatchProgress(LocalVideoSource.ID, "ep1_local", "S01E01", 600_000L, 2_700_000L, 100L),
                (WebDavSource.ID to "ep1_wd") to WatchProgress(WebDavSource.ID, "ep1_wd", "S01E01", 2_700_000L, 2_700_000L, 100L),
            ),
            prefs = null,
            sourceOrder = sourceOrder,
            unavailableSourceIds = emptySet(),
        )
        val ep1Tied = tied.seasons.single().episodes.first { it.episodeNumber == 1 }
        assertTrue("Tie on updatedAt must favor watched state", ep1Tied.isWatched)
    }

    private fun sampleMovieFile(
        sourceId: String,
        itemId: String,
        titleKey: String = "tmdb:movie:438631",
        height: Int? = 1080,
        sizeBytes: Long = 5_000_000_000L,
        durationMs: Long? = 9_000_000L,
        confidence: Float = 0.95f,
        locked: Boolean = false,
        matchSource: String = MatchSource.TMDB.name,
    ): LibraryFileEntity = LibraryFileEntity(
        sourceId = sourceId,
        itemId = itemId,
        folderPath = "/Movies",
        fileName = itemId.substringAfterLast('/'),
        sizeBytes = sizeBytes,
        modifiedAt = 1_000L,
        durationMs = durationMs,
        height = height,
        parsedTitle = "Dune",
        parsedYear = 2021,
        guessKind = GuessKind.MOVIE.name,
        titleKey = titleKey,
        matchState = MatchState.MATCHED.name,
        matchSource = matchSource,
        confidence = confidence,
        locked = locked,
        firstSeenAt = 1_000L,
        lastSeenAt = 1_000L,
    )

    private fun sampleEpFile(
        sourceId: String,
        itemId: String,
        season: Int,
        episode: Int,
        height: Int? = 1080,
    ): LibraryFileEntity = LibraryFileEntity(
        sourceId = sourceId,
        itemId = itemId,
        folderPath = "/Show/Season $season",
        fileName = "Show.S${season.toString().padStart(2, '0')}E${episode.toString().padStart(2, '0')}.mkv",
        sizeBytes = 2_000_000_000L,
        modifiedAt = 1_000L,
        durationMs = 2_700_000L,
        height = height,
        parsedTitle = "Show",
        guessKind = GuessKind.EPISODE.name,
        titleKey = "tmdb:tv:100",
        season = season,
        episode = episode,
        matchState = MatchState.MATCHED.name,
        matchSource = MatchSource.TMDB.name,
        confidence = 0.96f,
        locked = false,
        firstSeenAt = 1_000L,
        lastSeenAt = 1_000L,
    )
}
