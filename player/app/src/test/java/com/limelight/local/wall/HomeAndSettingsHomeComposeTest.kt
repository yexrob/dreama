package com.limelight.local.wall

import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.semantics.SemanticsProperties
import androidx.compose.ui.test.SemanticsMatcher
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.hasScrollAction
import androidx.compose.ui.test.hasText
import androidx.compose.ui.test.junit4.v2.createComposeRule
import androidx.compose.ui.test.onAllNodesWithText
import androidx.compose.ui.test.onNodeWithContentDescription
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollToKey
import androidx.compose.ui.test.performScrollToNode
import com.limelight.local.library.GuessKind
import com.limelight.local.library.HomeFavoriteRow
import com.limelight.local.library.HomeLibrarySnapshot
import com.limelight.local.library.HomeRowConfigMerger
import com.limelight.local.library.HomeRowEntity
import com.limelight.local.library.HomeRowIds
import com.limelight.local.library.LibraryFileEntity
import com.limelight.local.library.LibraryTab
import com.limelight.local.library.LibraryTitleCardRow
import com.limelight.local.library.MatchSource
import com.limelight.local.library.MatchState
import com.limelight.local.library.NfoProvider
import com.limelight.local.library.PluginShelfDescriptor
import com.limelight.local.library.ScanProgress
import com.limelight.local.library.TitleEntity
import com.limelight.local.library.TitleEpisodeEntity
import com.limelight.local.library.TitleKind
import com.limelight.local.library.TmdbProvider
import com.limelight.local.library.UpNextCardKind
import com.limelight.local.library.UpNextEntry
import com.limelight.local.media.Category
import com.limelight.local.media.Item
import com.limelight.local.media.ItemKind
import com.limelight.local.media.LocalVideoSource
import com.limelight.local.media.MediaSource
import com.limelight.local.media.Page as MediaPage
import com.limelight.local.media.PlaybackInfo
import com.limelight.local.media.Shelf
import com.limelight.local.media.Source
import com.limelight.local.media.SourceKind
import com.limelight.local.media.WatchProgress
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import java.io.IOException

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], qualifiers = "w1280dp-h720dp-mdpi")
class HomeAndSettingsHomeComposeTest {

    @get:Rule
    val composeRule = createComposeRule()

    private fun fakePluginSource(id: String = "plugin:jf", name: String = "Jellyfin"): MediaSource =
        object : MediaSource {
            override val source = Source(id, name, SourceKind.PLUGIN, "Jellyfin")
            override suspend fun home(): List<Shelf> = emptyList()
            override suspend fun browse(categoryId: String, page: Int): MediaPage<Item> = MediaPage(emptyList(), null)
            override suspend fun detail(itemId: String): Item = Item(itemId, ItemKind.MOVIE, itemId)
            override suspend fun playback(itemId: String): PlaybackInfo = throw UnsupportedOperationException()
        }

    private fun sampleTitle(key: String, kind: TitleKind, title: String, year: Int = 2024) = TitleEntity(
        titleKey = key,
        kind = kind.name,
        title = title,
        year = year,
        rating = 8.4f,
        voteCount = 1200,
        genres = """["科幻"]""",
        language = "zh-CN",
        provider = TmdbProvider.PROVIDER_TMDB,
        fetchedAt = 1000L,
        addedAt = 1000L,
        lastAddedAt = 1000L,
    )

    private fun sampleFile(
        itemId: String,
        titleKey: String?,
        season: Int? = null,
        episode: Int? = null,
    ) = LibraryFileEntity(
        sourceId = LocalVideoSource.ID,
        itemId = itemId,
        folderPath = "/Media",
        fileName = "$itemId.mkv",
        sizeBytes = 1_000_000L,
        modifiedAt = 1000L,
        parsedTitle = itemId,
        guessKind = if (season != null) GuessKind.EPISODE.name else if (titleKey != null) GuessKind.MOVIE.name else GuessKind.UNKNOWN.name,
        titleKey = titleKey,
        season = season,
        episode = episode,
        matchState = if (titleKey != null) MatchState.MATCHED.name else MatchState.UNMATCHED.name,
        matchSource = MatchSource.TMDB.name,
        confidence = 1.0f,
        locked = false,
        firstSeenAt = 1000L,
        lastSeenAt = 1000L,
    )

    @Test
    fun homeScreenContent_rendersHeroUpNextMergedRowsScanBadgeOfflinePluginAndEditFooter() {
        val jfSource = fakePluginSource("plugin:jf", "Jellyfin")
        val jfRowId = HomeRowIds.sourceShelf("plugin:jf", "latest")
        val homeRows = HomeRowConfigMerger.reconcile(
            stored = emptyList(),
            discoveredPluginRowIds = listOf(jfRowId),
            knownSourceIds = setOf("plugin:jf"),
        )

        val duneTitle = sampleTitle("tmdb:movie:1", TitleKind.MOVIE, "沙丘", 2021)
        val duneFile = sampleFile("m1", "tmdb:movie:1")
        val duneProgress = WatchProgress(LocalVideoSource.ID, "m1", "沙丘", 2_538_000L, 9_300_000L, 2000L)

        val showTitle = sampleTitle("tmdb:tv:2", TitleKind.SERIES, "双城之战", 2021)
        val ep5File = sampleFile("e5", "tmdb:tv:2", season = 1, episode = 5)
        val ep5Meta = TitleEpisodeEntity("tmdb:tv:2", 1, 5, "人人都是敌人", null, null, null, 42)

        val upNext = listOf(
            UpNextEntry.LibraryWork(
                titleKey = "tmdb:movie:1",
                title = duneTitle,
                file = duneFile,
                episodeMeta = null,
                kind = UpNextCardKind.RESUMABLE,
                seasonNumber = null,
                episodeNumber = null,
                isCrossSeason = false,
                progress = duneProgress,
                updatedAt = 2000L,
            ),
            UpNextEntry.LibraryWork(
                titleKey = "tmdb:tv:2",
                title = showTitle,
                file = ep5File,
                episodeMeta = ep5Meta,
                kind = UpNextCardKind.NEXT_EPISODE,
                seasonNumber = 1,
                episodeNumber = 5,
                isCrossSeason = false,
                progress = null,
                updatedAt = 1500L,
            ),
        )
        val recent = listOf(
            LibraryTitleCardRow("tmdb:movie:3", TitleKind.MOVIE.name, "银翼杀手", 2017, 8.1f, 5000, null, 3000L),
        )
        val movies = listOf(
            LibraryTitleCardRow("tmdb:movie:4", TitleKind.MOVIE.name, "星际穿越", 2014, 8.6f, 9000, null, 2500L),
        )
        // Notice: series & favorites intentionally empty -> must NOT appear on Home!
        val snapshot = HomeLibrarySnapshot(
            loadedOnce = true,
            upNext = upNext,
            recent = recent,
            movies = movies,
            series = emptyList(),
            favorites = emptyList(),
            otherVideos = emptyList(),
            nonEmptyRowIds = setOf(HomeRowIds.UP_NEXT, HomeRowIds.RECENT, HomeRowIds.MOVIES),
        )
        val nowMs = 1_800_000_000_000L
        val offlineShelf = PluginShelfDescriptor(
            rowId = jfRowId,
            sourceId = "plugin:jf",
            sourceName = "Jellyfin",
            shelfId = "latest",
            shelf = Shelf(
                Category("latest", "最近添加"),
                listOf(Item("jf1", ItemKind.MOVIE, "插件旧片")),
            ),
            cachedAtMs = nowMs - 15 * 60_000L,
            failure = IOException("offline"),
        )

        var openedEditHome = false
        var openedLibraryTab: LibraryTab? = null
        var retriedSource: String? = null
        var playedEntry: UpNextEntry? = null

        composeRule.setContent {
            DesignCanvas {
                HomeScreenContent(
                    homeRows = homeRows,
                    libraryState = snapshot,
                    pluginShelves = listOf(offlineShelf),
                    uncachedFailedPluginSources = emptyList(),
                    pluginSourcesSettled = true,
                    activeScanSourceName = "客厅 NAS",
                    activeScanProgress = ScanProgress(
                        done = 38,
                        total = 100,
                        running = true,
                    ),
                    homeComputers = emptyList(),
                    discoveredWebDav = null,
                    tmdbClient = null,
                    sourceById = { if (it == "plugin:jf") jfSource else null },
                    sourceNameFor = { if (it == LocalVideoSource.ID) "本机" else it },
                    onRetrySource = { retriedSource = it },
                    onPlayUpNext = { playedEntry = it },
                    onOpenUpNextDetail = {},
                    onOpenLibraryTitle = {},
                    onPlayOtherVideo = {},
                    onOpenLibraryTab = { openedLibraryTab = it },
                    onOpenPluginItem = { _, _ -> },
                    onOpenPluginShelfCategory = {},
                    onConnectComputer = {},
                    onOpenCastTab = {},
                    onOpenEditHome = { openedEditHome = true },
                    onEditWebDav = {},
                    onRequestStorage = {},
                    navBar = {},
                    nowMs = nowMs,
                )
            }
        }

        // Hero shows first Up Next work + CTA buttons + inline 「接下来看」 with resumable & next-ep cards
        composeRule.onNodeWithText("继续播放").assertIsDisplayed()
        composeRule.onNodeWithText("详情").assertIsDisplayed()
        composeRule.onNodeWithText("接下来看").assertIsDisplayed()
        composeRule.onNodeWithText("下一集").assertIsDisplayed()
        composeRule.onNodeWithText("第 5 集").assertIsDisplayed()

        // Tap 「继续播放」 on Hero -> invokes onPlayUpNext with first entry
        composeRule.onNodeWithText("继续播放").performClick()
        assertEquals("work:tmdb:movie:1", playedEntry?.stableKey)

        // Scroll to 「最近添加」 -> shows inline scan progress pill & poster card
        val verticalList = SemanticsMatcher.keyIsDefined(SemanticsProperties.VerticalScrollAxisRange)
        composeRule.onNode(verticalList).performScrollToKey(HomeRowIds.RECENT)
        composeRule.onNodeWithText("正在整理 客厅 NAS · 38 / 100").assertIsDisplayed()
        composeRule.onNodeWithText("银翼杀手").assertIsDisplayed()

        // Scroll to 「电影」 -> tapping title opens Library Movies tab
        composeRule.onNode(verticalList).performScrollToKey(HomeRowIds.MOVIES)
        composeRule.onNodeWithText("电影").performClick()
        assertEquals(LibraryTab.MOVIES, openedLibraryTab)

        // Empty enabled rows (「剧集」, 「收藏」) and disabled row (「其他视频」) are NOT rendered!
        assertEquals(0, composeRule.onAllNodesWithText("剧集").fetchSemanticsNodes().size)
        assertEquals(0, composeRule.onAllNodesWithText("收藏").fetchSemanticsNodes().size)
        assertEquals(0, composeRule.onAllNodesWithText("其他视频").fetchSemanticsNodes().size)

        // Scroll to offline cached plugin shelf -> shows cached notice + retry button + dimmed item
        composeRule.onNode(verticalList).performScrollToKey(jfRowId)
        composeRule.onNodeWithText("连不上 Jellyfin，下面是 15 分钟前的内容").assertIsDisplayed()
        composeRule.onNodeWithText("重试").performClick()
        assertEquals("plugin:jf", retriedSource)

        // Scroll to bottom 「编辑首页」 entry
        composeRule.onNode(verticalList).performScrollToKey("edit-home-footer")
        composeRule.onNodeWithText("编辑首页").performClick()
        assertTrue(openedEditHome)
    }

    @Test
    fun settingsHomeEditorPane_pickUpMoveUpDownDoneAndResetDefault() {
        val jfRowId = HomeRowIds.sourceShelf("plugin:jf", "latest")
        val pluginDesc = PluginShelfDescriptor(
            rowId = jfRowId,
            sourceId = "plugin:jf",
            sourceName = "Jellyfin",
            shelfId = "latest",
            shelf = Shelf(Category("latest", "最近添加"), listOf(Item("1", ItemKind.MOVIE, "A"))),
        )
        var rows by mutableStateOf(
            HomeRowConfigMerger.reconcile(
                stored = emptyList(),
                discoveredPluginRowIds = listOf(jfRowId),
                knownSourceIds = setOf("plugin:jf"),
            ),
        )
        var resetCalled = false

        composeRule.setContent {
            DesignCanvas {
                SettingsHomeEditorPane(
                    rows = rows,
                    pluginDescriptors = mapOf(jfRowId to pluginDesc),
                    emptyRowIds = setOf(HomeRowIds.FAVORITES, HomeRowIds.OTHER),
                    onToggleEnabled = { id, enabled ->
                        rows = HomeRowConfigMerger.setEnabled(rows, id, enabled)
                    },
                    onMoveUp = { id, visibleIds ->
                        rows = HomeRowConfigMerger.moveUp(rows, id, visibleIds)
                    },
                    onMoveDown = { id, visibleIds ->
                        rows = HomeRowConfigMerger.moveDown(rows, id, visibleIds)
                    },
                    onResetDefault = {
                        resetCalled = true
                        rows = HomeRowConfigMerger.resetDefaults(listOf(jfRowId))
                    },
                )
            }
        }

        // Empty row displays 「现在是空的」 hint
        composeRule.onNodeWithText("收藏").assertIsDisplayed()
        composeRule.onNodeWithText("现在是空的").assertIsDisplayed()

        // Pick up 「收藏」 (initially 5th row) -> stationary bottom move bar appears
        composeRule.onNodeWithContentDescription("移动「收藏」").performClick()
        composeRule.waitForIdle()
        composeRule.onNodeWithText("正在移动「收藏」· 第 5 行").assertIsDisplayed()
        composeRule.onNodeWithText("上移").assertIsDisplayed()
        composeRule.onNodeWithText("下移").assertIsDisplayed()
        composeRule.onNodeWithText("完成").assertIsDisplayed()

        // Tap 「上移」 twice -> updates to 第 3 行
        composeRule.onNodeWithText("上移").performClick()
        composeRule.waitForIdle()
        composeRule.onNodeWithText("正在移动「收藏」· 第 4 行").assertIsDisplayed()
        composeRule.onNodeWithText("上移").performClick()
        composeRule.waitForIdle()
        composeRule.onNodeWithText("正在移动「收藏」· 第 3 行").assertIsDisplayed()
        assertEquals(2, rows.indexOfFirst { it.rowId == HomeRowIds.FAVORITES })

        // Tap 「下移」 once -> 第 4 行
        composeRule.onNodeWithText("下移").performClick()
        composeRule.waitForIdle()
        composeRule.onNodeWithText("正在移动「收藏」· 第 4 行").assertIsDisplayed()
        assertEquals(3, rows.indexOfFirst { it.rowId == HomeRowIds.FAVORITES })

        // Tap 「完成」 -> drops moving state and hides bottom bar
        composeRule.onNodeWithText("完成").performClick()
        composeRule.waitForIdle()
        assertEquals(0, composeRule.onAllNodesWithText("完成").fetchSemanticsNodes().size)

        // Scroll to 「恢复默认」 -> restores original order
        composeRule.onNode(hasScrollAction()).performScrollToNode(hasText("恢复默认"))
        composeRule.onNodeWithText("恢复默认").performClick()
        composeRule.waitForIdle()
        assertTrue(resetCalled)
        assertEquals(4, rows.indexOfFirst { it.rowId == HomeRowIds.FAVORITES })
    }

    @Test
    fun homeScreenContent_allRowsDisabledShowsAllHiddenState_andStandaloneUpNextShowsCrossSeasonLabel() {
        val disabledRows = HomeRowIds.defaultBuiltInRows().map { it.copy(enabled = false) }
        val nonEmptySnap = HomeLibrarySnapshot(
            loadedOnce = true,
            recent = listOf(LibraryTitleCardRow("m1", TitleKind.MOVIE.name, "沙丘", 2021, 8.2f, 5000, null, 100L)),
            nonEmptyRowIds = setOf(HomeRowIds.RECENT),
        )
        var openedEdit = false
        var showHiddenMode by mutableStateOf(true)

        val reorderedRows = listOf(
            HomeRowEntity(HomeRowIds.RECENT, 0, true),
            HomeRowEntity(HomeRowIds.UP_NEXT, 1, true),
            HomeRowEntity(HomeRowIds.FAVORITES, 2, true),
        )
        val crossSeasonEntry = UpNextEntry.LibraryWork(
            titleKey = "tmdb:tv:7",
            title = sampleTitle("tmdb:tv:7", TitleKind.SERIES, "权力的游戏", 2011),
            file = sampleFile("s2e1", "tmdb:tv:7", season = 2, episode = 1),
            episodeMeta = TitleEpisodeEntity("tmdb:tv:7", 2, 1, "北境永不遗忘", null, null, null, 52),
            kind = UpNextCardKind.NEXT_EPISODE,
            seasonNumber = 2,
            episodeNumber = 1,
            isCrossSeason = true,
            progress = null,
            updatedAt = 2000L,
        )
        val favSnap = HomeLibrarySnapshot(
            loadedOnce = true,
            upNext = listOf(crossSeasonEntry),
            recent = listOf(LibraryTitleCardRow("m1", TitleKind.MOVIE.name, "沙丘", 2021, 8.2f, 5000, null, 100L)),
            favorites = listOf(
                HomeFavoriteRow(
                    titleKey = "m2",
                    kind = TitleKind.MOVIE.name,
                    title = "星际穿越",
                    year = 2014,
                    rating = null,
                    voteCount = null,
                    posterUrl = null,
                    backdropUrl = null,
                    provider = TmdbProvider.PROVIDER_TMDB,
                    lastAddedAt = 500L,
                    favoriteAt = 500L,
                ),
            ),
            nonEmptyRowIds = setOf(HomeRowIds.UP_NEXT, HomeRowIds.RECENT, HomeRowIds.FAVORITES),
        )

        composeRule.setContent {
            DesignCanvas {
                HomeScreenContent(
                    homeRows = if (showHiddenMode) disabledRows else reorderedRows,
                    libraryState = if (showHiddenMode) nonEmptySnap else favSnap,
                    pluginShelves = emptyList(),
                    uncachedFailedPluginSources = emptyList(),
                    pluginSourcesSettled = true,
                    activeScanSourceName = null,
                    activeScanProgress = null,
                    homeComputers = emptyList(),
                    discoveredWebDav = null,
                    tmdbClient = null,
                    sourceById = { null },
                    sourceNameFor = { "本机" },
                    onPlayUpNext = {},
                    onOpenUpNextDetail = {},
                    onOpenLibraryTitle = {},
                    onPlayOtherVideo = {},
                    onOpenLibraryTab = {},
                    onOpenPluginItem = { _, _ -> },
                    onOpenPluginShelfCategory = {},
                    onConnectComputer = {},
                    onOpenCastTab = {},
                    onOpenEditHome = { openedEdit = true },
                    onEditWebDav = {},
                    onRequestStorage = {},
                    navBar = {},
                )
            }
        }

        // All rows hidden shows recovery prompt + 编辑首页 button
        composeRule.onNodeWithText("首页的行已全部关闭").assertIsDisplayed()
        composeRule.onNodeWithText("编辑首页").performClick()
        assertTrue(openedEdit)

        // Switch to reordered rows where 「接下来看」 is row #2 (standalone) + cross-season S2E1 + 「收藏」 row
        val verticalList = SemanticsMatcher.keyIsDefined(SemanticsProperties.VerticalScrollAxisRange)
        showHiddenMode = false
        composeRule.waitForIdle()
        composeRule.onNodeWithText("播放 · 第 2 季第 1 集").assertIsDisplayed()
        composeRule.onNode(verticalList).performScrollToNode(hasText("接下来看"))
        composeRule.onNodeWithText("第 2 季第 1 集").assertIsDisplayed()
        composeRule.onNode(verticalList).performScrollToNode(hasText("收藏"))
        composeRule.onNodeWithText("星际穿越").assertIsDisplayed()
    }

    @Test
    fun homeScreenContent_rendersLoadingPluginSkeletonRow_andInvokesOnRowDisposeWhenLeavingHome() {
        val loadingPlugin = fakePluginSource("plugin:emby", "Emby")
        val disposedRowIds = mutableListOf<String>()
        var mountHome by mutableStateOf(true)
        val snap = HomeLibrarySnapshot(
            loadedOnce = true,
            recent = listOf(LibraryTitleCardRow("m1", TitleKind.MOVIE.name, "沙丘", 2021, 8.2f, 5000, null, 100L)),
            nonEmptyRowIds = setOf(HomeRowIds.RECENT),
        )

        composeRule.setContent {
            DesignCanvas {
                if (mountHome) {
                    HomeScreenContent(
                        homeRows = HomeRowIds.defaultBuiltInRows(),
                        libraryState = snap,
                        pluginShelves = emptyList(),
                        loadingPluginSources = listOf(loadingPlugin),
                        uncachedFailedPluginSources = emptyList(),
                        pluginSourcesSettled = false,
                        activeScanSourceName = null,
                        activeScanProgress = null,
                        homeComputers = emptyList(),
                        discoveredWebDav = null,
                        tmdbClient = null,
                        sourceById = { if (it == "plugin:emby") loadingPlugin else null },
                        sourceNameFor = { "本机" },
                        onRowDispose = { disposedRowIds += it },
                        onPlayUpNext = {},
                        onOpenUpNextDetail = {},
                        onOpenLibraryTitle = {},
                        onPlayOtherVideo = {},
                        onOpenLibraryTab = {},
                        onOpenPluginItem = { _, _ -> },
                        onOpenPluginShelfCategory = {},
                        onConnectComputer = {},
                        onOpenCastTab = {},
                        onOpenEditHome = {},
                        onEditWebDav = {},
                        onRequestStorage = {},
                        navBar = {},
                    )
                }
            }
        }

        val verticalList = SemanticsMatcher.keyIsDefined(SemanticsProperties.VerticalScrollAxisRange)
        composeRule.onNode(verticalList).performScrollToKey("plugin:emby/loading")
        composeRule.onNodeWithText("Emby").assertIsDisplayed()

        // Unmount Home -> triggers RowRayHoverEffect onDispose so hovered rows never stay stuck!
        mountHome = false
        composeRule.waitForIdle()
        assertTrue(HomeRowIds.RECENT in disposedRowIds)
    }

    /** P6 R2 residual #3: loading plugin skeleton renders at its configured position in home_rows and is suppressed when all rows of that plugin are disabled. */
    @Test
    fun homeScreenContent_placesLoadingSkeletonAtConfiguredPosition_andSuppressesWhenDisabled() {
        val enabledPlugin = fakePluginSource("plugin:jf", "Jellyfin")
        val disabledPlugin = fakePluginSource("plugin:plex", "Plex")
        val jfRowId = HomeRowIds.sourceShelf("plugin:jf", "latest")
        val plexRowId = HomeRowIds.sourceShelf("plugin:plex", "movies")
        // Put Jellyfin ABOVE Movies (pos 1) and disable Plex completely (pos 3)
        val configuredRows = listOf(
            HomeRowEntity(HomeRowIds.RECENT, 0, enabled = true),
            HomeRowEntity(jfRowId, 1, enabled = true),
            HomeRowEntity(HomeRowIds.MOVIES, 2, enabled = true),
            HomeRowEntity(plexRowId, 3, enabled = false),
        )
        val snap = HomeLibrarySnapshot(
            loadedOnce = true,
            recent = listOf(LibraryTitleCardRow("m1", TitleKind.MOVIE.name, "沙丘", 2021, 8.2f, 5000, null, 100L)),
            movies = listOf(LibraryTitleCardRow("m2", TitleKind.MOVIE.name, "星际穿越", 2014, 8.6f, 9000, null, 200L)),
            nonEmptyRowIds = setOf(HomeRowIds.RECENT, HomeRowIds.MOVIES),
        )
        val listState = androidx.compose.foundation.lazy.LazyListState()

        composeRule.setContent {
            DesignCanvas {
                HomeScreenContent(
                    homeRows = configuredRows,
                    libraryState = snap,
                    pluginShelves = emptyList(),
                    loadingPluginSources = listOf(enabledPlugin, disabledPlugin),
                    uncachedFailedPluginSources = emptyList(),
                    pluginSourcesSettled = false,
                    activeScanSourceName = null,
                    activeScanProgress = null,
                    homeComputers = emptyList(),
                    discoveredWebDav = null,
                    tmdbClient = null,
                    listState = listState,
                    sourceById = {
                        when (it) {
                            "plugin:jf" -> enabledPlugin
                            "plugin:plex" -> disabledPlugin
                            else -> null
                        }
                    },
                    sourceNameFor = { "本机" },
                    onPlayUpNext = {},
                    onOpenUpNextDetail = {},
                    onOpenLibraryTitle = {},
                    onPlayOtherVideo = {},
                    onOpenLibraryTab = {},
                    onOpenPluginItem = { _, _ -> },
                    onOpenPluginShelfCategory = {},
                    onConnectComputer = {},
                    onOpenCastTab = {},
                    onOpenEditHome = {},
                    onEditWebDav = {},
                    onRequestStorage = {},
                    navBar = {},
                )
            }
        }

        val verticalList = SemanticsMatcher.keyIsDefined(SemanticsProperties.VerticalScrollAxisRange)
        // Disabled plugin must NOT emit any loading skeleton row!
        assertEquals(0, composeRule.onAllNodesWithText("Plex").fetchSemanticsNodes().size)

        // Verify Jellyfin loading skeleton sits strictly between RECENT and MOVIES in LazyColumn layout order
        composeRule.onNode(verticalList).performScrollToKey("plugin:jf/loading")
        composeRule.onNodeWithText("Jellyfin").assertIsDisplayed()
        val visibleKeys = listState.layoutInfo.visibleItemsInfo.map { it.key.toString() }
        val jfIndex = visibleKeys.indexOf("plugin:jf/loading")
        val moviesIndex = visibleKeys.indexOf(HomeRowIds.MOVIES)
        assertTrue("Expected plugin:jf/loading in visible items: $visibleKeys", jfIndex >= 0)
        if (moviesIndex >= 0) {
            assertTrue("Expected Jellyfin loading skeleton ($jfIndex) BEFORE Movies ($moviesIndex)", jfIndex < moviesIndex)
        } else {
            // Scroll to MOVIES and verify its index > jf's absolute item index
            val jfAbsoluteIndex = listState.layoutInfo.visibleItemsInfo[jfIndex].index
            composeRule.onNode(verticalList).performScrollToKey(HomeRowIds.MOVIES)
            val moviesAbsIndex = listState.layoutInfo.visibleItemsInfo.first { it.key == HomeRowIds.MOVIES }.index
            assertTrue("Expected Jellyfin ($jfAbsoluteIndex) BEFORE Movies ($moviesAbsIndex)", jfAbsoluteIndex < moviesAbsIndex)
        }
    }

    @Test
    fun homeHero_fromLibraryCard_hidesNullVoteTmdbRatingAndShowsNfo() {
        var provider by mutableStateOf(TmdbProvider.PROVIDER_TMDB)
        composeRule.setContent {
            DesignCanvas {
                val card = LibraryTitleCardRow("m1", TitleKind.MOVIE.name, "测试影片", 2024, 9.0f, null, null, 100L, provider)
                HomeScreenContent(
                    homeRows = HomeRowIds.defaultBuiltInRows(),
                    libraryState = HomeLibrarySnapshot(loadedOnce = true, recent = listOf(card), nonEmptyRowIds = setOf(HomeRowIds.RECENT)),
                    pluginShelves = emptyList(), uncachedFailedPluginSources = emptyList(), pluginSourcesSettled = true,
                    activeScanSourceName = null, activeScanProgress = null, homeComputers = emptyList(),
                    discoveredWebDav = null, tmdbClient = null, sourceById = { null }, sourceNameFor = { "本机" },
                    onPlayUpNext = {}, onOpenUpNextDetail = {}, onOpenLibraryTitle = {}, onPlayOtherVideo = {},
                    onOpenLibraryTab = {}, onOpenPluginItem = { _, _ -> }, onOpenPluginShelfCategory = {},
                    onConnectComputer = {}, onOpenCastTab = {}, onOpenEditHome = {}, onEditWebDav = {},
                    onRequestStorage = {}, navBar = {},
                )
            }
        }
        assertTrue(composeRule.onAllNodesWithText("测试影片").fetchSemanticsNodes().isNotEmpty())
        assertEquals(0, composeRule.onAllNodesWithText("9.0", substring = true).fetchSemanticsNodes().size)
        provider = NfoProvider.PROVIDER_NFO
        composeRule.waitForIdle()
        composeRule.onNodeWithText("9.0", substring = true).assertIsDisplayed()
    }
}
