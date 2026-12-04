package com.limelight.local.wall

import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.snapping.rememberSnapFlingBehavior
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyListState
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Icon
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.zIndex
import com.limelight.R
import com.limelight.local.library.HomeFavoriteRow
import com.limelight.local.library.HomeLibrarySnapshot
import com.limelight.local.library.HomeRowEntity
import com.limelight.local.library.HomeRowIds
import com.limelight.local.library.LibraryFileEntity
import com.limelight.local.library.LibraryFormatting
import com.limelight.local.library.LibraryGridWindowMerger
import com.limelight.local.library.LibraryRating
import com.limelight.local.library.LibraryTab
import com.limelight.local.library.LibraryTitleCardRow
import com.limelight.local.library.MetaArtKind
import com.limelight.local.library.PluginFavoriteKey
import com.limelight.local.library.PluginShelfDescriptor
import com.limelight.local.library.ScanProgress
import com.limelight.local.library.TitleKind
import com.limelight.local.library.TmdbClient
import com.limelight.local.library.UpNextCardKind
import com.limelight.local.library.UpNextEntry
import com.limelight.local.media.Artwork
import com.limelight.local.media.Artworks
import com.limelight.local.media.Item
import com.limelight.local.media.ItemKind
import com.limelight.local.media.LocalVideoSource
import com.limelight.local.media.MediaSource
import com.limelight.local.media.SourceKind
import com.limelight.local.media.SourceNeedsAuthException
import com.limelight.local.media.SourceNeedsSetupException
import com.limelight.local.stream.ComputerListMerger
import com.limelight.local.stream.StreamingComputer
import kotlinx.coroutines.delay

/** Unified Hero model rendered at the top of Home (`home.html#default`). */
internal sealed interface HomeHero {
    data class FromUpNext(val entry: UpNextEntry) : HomeHero
    data class FromLibraryCard(val card: LibraryTitleCardRow) : HomeHero
    data class FromPluginItem(val source: MediaSource, val item: Item) : HomeHero
}

/**
 * Infuse-style Home screen (`design-opus/mockups/home.html`, `docs/specs/09-infuse-home.md` P6):
 * - Hero (first item of 「接下来看」, or newest merged work / plugin item)
 * - Ordered & toggleable rows driven by Room `home_rows`:
 *   「接下来看」(max 20) · 「最近添加」(max 30, inline scan progress) · 「电影 ›」(max 30, unwatched) ·
 *   「剧集 ›」(max 30, unwatched) · 「收藏」(max 30) · 「其他视频 ›」(max 30, default off) ·
 *   plugin source rows (`src:<sourceId>:<shelfId>`, with dimmed cached fallback when offline)
 * - Per-row ray-hover stability (§3.11.4): hovering freezes ONLY that row; ray exit commits after 300 ms
 * - Paired & online PCs row when available, followed by 「编辑首页」 entry into Settings › 首页.
 */
@Composable
fun HomeScreen(model: WallModel, nav: WallNav) {
    val sources by model.sources.collectAsState()
    val homeRows by model.homeRows.collectAsState()
    val libraryState by model.homeLibraryState.collectAsState()
    val scanProgress by model.libraryScanProgress.collectAsState()
    val tmdbClient by model.tmdbClient.collectAsState()
    val allComputers by model.streaming.computers.collectAsState()
    val discovered by model.discovered.collectAsState()
    val lockedSources by model.lockedSources.collectAsState()
    val homeComputers = remember(allComputers) { ComputerListMerger.homeScreenComputers(allComputers) }

    val listState = nav.keep(Page.Tabs(Tab.Home), "list") { LazyListState() }
    val pluginSources = remember(sources) { sources.filter { it.source.kind == SourceKind.PLUGIN } }
    val pluginShelves by remember(sources) {
        derivedStateOf { model.buildPluginShelfDescriptors() }
    }
    val pluginLoads by remember(pluginSources) {
        derivedStateOf { pluginSources.map { it to model.shelves[it.source.id] } }
    }
    val activeScanEntry = remember(scanProgress) {
        scanProgress.entries.firstOrNull { it.value.running }
    }

    val uncachedFailedPluginSources = remember(pluginLoads, pluginShelves) {
        val cachedIds = pluginShelves.filter { it.shelf.items.isNotEmpty() }.mapTo(HashSet()) { it.sourceId }
        pluginLoads.mapNotNull { (src, load) ->
            if (load is Load.Failed && src.source.id !in cachedIds) src to load.error else null
        }
    }
    val loadingPluginSources = remember(pluginLoads, pluginShelves) {
        val cachedIds = pluginShelves.filter { it.shelf.items.isNotEmpty() }.mapTo(HashSet()) { it.sourceId }
        pluginLoads.mapNotNull { (src, load) ->
            if ((load == null || load is Load.Loading) && src.source.id !in cachedIds) src else null
        }
    }
    val pluginSourcesSettled = remember(pluginLoads) {
        pluginLoads.none { (_, load) -> load == null || load is Load.Loading }
    }

    LaunchedEffect(Unit) {
        model.onHomeScreenEntered()
    }
    DisposableEffect(Unit) {
        onDispose {
            model.clearAllHomeHovers()
        }
    }

    HomeScreenContent(
        homeRows = homeRows,
        libraryState = libraryState,
        pluginShelves = pluginShelves,
        loadingPluginSources = loadingPluginSources,
        uncachedFailedPluginSources = uncachedFailedPluginSources,
        pluginSourcesSettled = pluginSourcesSettled,
        activeScanSourceName = activeScanEntry?.let { model.sourceDisplayName(it.key) },
        activeScanProgress = activeScanEntry?.value,
        homeComputers = homeComputers,
        discoveredWebDav = discovered,
        tmdbClient = tmdbClient,
        listState = listState,
        sourceById = { model.source(it) },
        sourceNameFor = { model.sourceDisplayName(it) },
        lookupCachedPluginItem = { sid, iid -> model.lookupCachedPluginItem(sid, iid) },
        needsPermissionReconfirm = { model.needsPermissionReconfirm(it) },
        onRetrySource = { model.refresh(it) },
        onRowHoverChanged = { rowId, hovered ->
            model.homeLibraryFeed.setRowHovered(rowId, hovered)
        },
        onFlushRow = { rowId ->
            model.homeLibraryFeed.flushRowIfEligible(rowId)
        },
        onRowDispose = { rowId ->
            model.clearHomeRowHover(rowId)
        },
        onPlayUpNext = { entry ->
            when (entry) {
                is UpNextEntry.LibraryWork -> nav.playLibraryFile(
                    sourceId = entry.file.sourceId,
                    itemId = entry.file.itemId,
                    fallbackTitle = entry.title.title,
                    startMs = if (entry.kind == UpNextCardKind.RESUMABLE) entry.progress?.positionMs ?: 0L else 0L,
                )
                is UpNextEntry.OtherVideo -> nav.playLibraryFile(
                    sourceId = entry.file.sourceId,
                    itemId = entry.file.itemId,
                    fallbackTitle = entry.file.parsedTitle.ifBlank { entry.file.fileName },
                    startMs = entry.progress.positionMs,
                )
                is UpNextEntry.PluginItem -> {
                    val src = model.source(entry.sourceId)
                    if (src != null) {
                        nav.play(src, entry.entry.item, entry.entry.progress.positionMs)
                    }
                }
            }
        },
        onOpenUpNextDetail = { entry ->
            when (entry) {
                is UpNextEntry.LibraryWork -> nav.openLibraryTitle(entry.titleKey)
                is UpNextEntry.PluginItem -> {
                    model.source(entry.sourceId)?.let { src -> nav.detail(src, entry.entry.item) }
                }
                is UpNextEntry.OtherVideo -> Unit
            }
        },
        onOpenLibraryTitle = { titleKey -> nav.openLibraryTitle(titleKey) },
        onPlayOtherVideo = { file ->
            nav.playLibraryFile(
                sourceId = file.sourceId,
                itemId = file.itemId,
                fallbackTitle = file.parsedTitle.ifBlank { file.fileName },
                startMs = 0L,
            )
        },
        onOpenLibraryTab = { tab -> nav.openLibraryTab(tab) },
        onOpenPluginItem = { src, item -> nav.item(src, item) },
        onOpenPluginShelfCategory = { desc ->
            val src = model.source(desc.sourceId)
            if (src != null) {
                val catId = desc.shelf.moreCategoryId ?: desc.shelf.category.id
                if (catId.isNotBlank()) {
                    nav.category(src, catId, desc.displayTitle, desc.shelf.category.count)
                } else {
                    nav.openLibrarySelecting(src.source.id)
                }
            }
        },
        onConnectComputer = { pc ->
            nav.tab(Tab.Cast)
            nav.connectComputer(pc)
        },
        onOpenCastTab = { nav.tab(Tab.Cast) },
        onOpenEditHome = { nav.openSettingsHome() },
        onEditWebDav = { suggested -> nav.editWebDav(suggested) },
        onRequestStorage = nav.storage,
        lockedSources = lockedSources,
        onUnlockSources = { ids -> nav.requireUnlock(ids) {} },
        navBar = { solid ->
            NavBar(Tab.Home, nav::tab, nav::openSettings, solid = solid, onSearch = nav::openSearch)
        },
        errorActionButtons = { presentation, src, small ->
            SourceErrorActionButtons(
                presentation = presentation,
                source = src,
                nav = nav,
                onRetry = { model.refresh(src.source.id) },
                small = small,
                primaryAsWhite = false,
            )
        },
    )
}

@Composable
internal fun HomeScreenContent(
    homeRows: List<HomeRowEntity>,
    libraryState: HomeLibrarySnapshot,
    pluginShelves: List<PluginShelfDescriptor>,
    loadingPluginSources: List<MediaSource> = emptyList(),
    uncachedFailedPluginSources: List<Pair<MediaSource, Throwable>>,
    pluginSourcesSettled: Boolean,
    activeScanSourceName: String?,
    activeScanProgress: ScanProgress?,
    homeComputers: List<StreamingComputer>,
    discoveredWebDav: String?,
    tmdbClient: TmdbClient?,
    listState: LazyListState = rememberLazyListState(),
    sourceById: (String) -> MediaSource?,
    sourceNameFor: (String) -> String,
    lookupCachedPluginItem: (String, String) -> Item? = { _, _ -> null },
    needsPermissionReconfirm: (MediaSource) -> Boolean = { false },
    onRetrySource: (String) -> Unit = {},
    onRowHoverChanged: suspend (rowId: String, hovered: Boolean) -> Boolean = { _, _ -> false },
    onFlushRow: suspend (rowId: String) -> Unit = {},
    onRowDispose: (rowId: String) -> Unit = {},
    rayLeaveCommitDelayMs: Long = LibraryGridWindowMerger.RAY_LEAVE_COMMIT_DELAY_MS,
    onPlayUpNext: (UpNextEntry) -> Unit,
    onOpenUpNextDetail: (UpNextEntry) -> Unit,
    onOpenLibraryTitle: (String) -> Unit,
    onPlayOtherVideo: (LibraryFileEntity) -> Unit,
    onOpenLibraryTab: (LibraryTab) -> Unit,
    onOpenPluginItem: (MediaSource, Item) -> Unit,
    onOpenPluginShelfCategory: (PluginShelfDescriptor) -> Unit,
    onConnectComputer: (StreamingComputer) -> Unit,
    onOpenCastTab: () -> Unit,
    onOpenEditHome: () -> Unit,
    onEditWebDav: (String?) -> Unit,
    onRequestStorage: () -> Unit,
    /** Protected sources that are closed now: named on Home so their missing films make sense. */
    lockedSources: List<LockedSourceTile> = emptyList(),
    onUnlockSources: (List<String>) -> Unit = {},
    navBar: @Composable (solid: Boolean) -> Unit,
    errorActionButtons: @Composable (SourceErrorPresentation, MediaSource, Boolean) -> Unit = { _, src, small ->
        WallButton(
            text = stringResource(R.string.action_retry),
            onClick = { onRetrySource(src.source.id) },
            icon = WallIcons.Refresh,
            small = small,
        )
    },
    nowMs: Long = System.currentTimeMillis(),
) {
    val scrolled by remember(listState) {
        derivedStateOf { listState.firstVisibleItemIndex > 0 || listState.firstVisibleItemScrollOffset > 120 }
    }
    val shelfByRowId = remember(pluginShelves) { pluginShelves.associateBy { it.rowId } }
    val orderedRows = remember(homeRows) { homeRows.sortedBy { it.position } }

    // Place each loading plugin's skeleton at its first enabled configured row in `home_rows`,
    // append at the bottom only when no rows for that plugin exist yet, and suppress completely
    // when all stored rows for that plugin are disabled.
    val (loadingByFirstEnabledRowId, unplacedLoadingSources) = remember(orderedRows, loadingPluginSources) {
        val placed = LinkedHashMap<String, MediaSource>()
        val unplaced = ArrayList<MediaSource>()
        for (src in loadingPluginSources) {
            val prefix = HomeRowIds.sourcePrefix(src.source.id)
            val storedForSource = orderedRows.filter { it.rowId.startsWith(prefix) }
            if (storedForSource.isEmpty()) {
                unplaced += src
            } else {
                val firstEnabled = storedForSource.firstOrNull { it.enabled }
                if (firstEnabled != null) {
                    placed[firstEnabled.rowId] = src
                }
            }
        }
        placed to unplaced
    }

    // Determine which enabled rows are actually non-empty and visible right now
    val visibleEnabledRows = remember(orderedRows, libraryState, shelfByRowId) {
        orderedRows.filter { row ->
            if (!row.enabled) return@filter false
            when (row.rowId) {
                HomeRowIds.UP_NEXT -> libraryState.upNext.isNotEmpty()
                HomeRowIds.RECENT -> libraryState.recent.isNotEmpty()
                HomeRowIds.MOVIES -> libraryState.movies.isNotEmpty()
                HomeRowIds.SERIES -> libraryState.series.isNotEmpty()
                HomeRowIds.FAVORITES -> libraryState.favorites.isNotEmpty()
                HomeRowIds.OTHER -> libraryState.otherVideos.isNotEmpty()
                else -> shelfByRowId[row.rowId]?.shelf?.items?.isNotEmpty() == true
            }
        }
    }

    val firstVisibleRowId = visibleEnabledRows.firstOrNull()?.rowId
    val upNextMergedIntoHero = firstVisibleRowId == HomeRowIds.UP_NEXT && libraryState.upNext.isNotEmpty()

    // Hero priority (§3.1): first card of 「接下来看」 -> newest recent work -> first movie/series -> first plugin item
    val hero: HomeHero? = remember(visibleEnabledRows, libraryState, shelfByRowId, sourceById) {
        val upNextFirst = if (orderedRows.any { it.rowId == HomeRowIds.UP_NEXT && it.enabled }) {
            libraryState.upNext.firstOrNull()
        } else {
            null
        }
        when {
            upNextFirst != null -> HomeHero.FromUpNext(upNextFirst)
            libraryState.recent.isNotEmpty() -> HomeHero.FromLibraryCard(libraryState.recent.first())
            libraryState.movies.isNotEmpty() -> HomeHero.FromLibraryCard(libraryState.movies.first())
            libraryState.series.isNotEmpty() -> HomeHero.FromLibraryCard(libraryState.series.first())
            else -> visibleEnabledRows.firstNotNullOfOrNull { row ->
                val desc = shelfByRowId[row.rowId] ?: return@firstNotNullOfOrNull null
                val src = sourceById(desc.sourceId) ?: return@firstNotNullOfOrNull null
                desc.shelf.items.firstOrNull { !it.isFolder }?.let { HomeHero.FromPluginItem(src, it) }
            }
        }
    }

    val hasAnyContent = visibleEnabledRows.isNotEmpty() || homeComputers.isNotEmpty() || lockedSources.isNotEmpty()
    val hasAnyDisabledRows = orderedRows.any { !it.enabled }
    val isScanning = activeScanProgress?.running == true
    val effectivePluginSourcesSettled = pluginSourcesSettled ||
        (loadingPluginSources.isNotEmpty() && loadingByFirstEnabledRowId.isEmpty() && unplacedLoadingSources.isEmpty())
    val settled = libraryState.loadedOnce && effectivePluginSourcesSettled
    val hasActionableFailures = uncachedFailedPluginSources.any { (src, err) ->
        err !is SourceNeedsSetupException || src.source.kind != SourceKind.LOCAL
    }
    val allRowsDisabledOnly = settled && !hasAnyContent && !hasActionableFailures &&
        hasAnyDisabledRows && orderedRows.none { it.enabled }

    Box(Modifier.fillMaxSize()) {
        when {
            allRowsDisabledOnly -> {
                AllRowsHiddenState(onOpenEditHome = onOpenEditHome)
            }
            settled && !hasAnyContent && !hasActionableFailures && !isScanning -> {
                HomeEmptyState(
                    foundWebDav = discoveredWebDav,
                    onEditWebDav = onEditWebDav,
                    onRequestStorage = onRequestStorage,
                    onOpenCast = onOpenCastTab,
                )
            }
            !settled && !hasAnyContent -> {
                HomeSkeleton()
            }
            else -> {
                LazyColumn(
                    modifier = Modifier.fillMaxSize(),
                    state = listState,
                    contentPadding = PaddingValues(bottom = 72.dp),
                ) {
                    if (hero != null) {
                        item("hero") {
                            HomeHeroBlock(
                                hero = hero,
                                inlineUpNext = if (upNextMergedIntoHero) libraryState.upNext else emptyList(),
                                tmdbClient = tmdbClient,
                                sourceById = sourceById,
                                sourceNameFor = sourceNameFor,
                                rayLeaveCommitDelayMs = rayLeaveCommitDelayMs,
                                onRowHoverChanged = onRowHoverChanged,
                                onFlushRow = onFlushRow,
                                onRowDispose = onRowDispose,
                                onPlayUpNext = onPlayUpNext,
                                onOpenUpNextDetail = onOpenUpNextDetail,
                                onOpenLibraryTitle = onOpenLibraryTitle,
                                onOpenPluginItem = onOpenPluginItem,
                            )
                        }
                    } else {
                        item("top-spacer") { Spacer(Modifier.height(96.dp)) }
                    }

                    // Show scan status line even if 「最近添加」 has no committed cards yet during initial scan
                    if (isScanning && libraryState.recent.isEmpty() && activeScanSourceName != null) {
                        val prog = activeScanProgress
                        item("initial-scan-banner") {
                            Row(
                                modifier = Modifier.padding(start = Wall.Margin, top = 28.dp),
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(12.dp),
                            ) {
                                BreathingDot(Wall.Text2)
                                Text(
                                    text = stringResource(
                                        R.string.lib_scanning_progress,
                                        activeScanSourceName,
                                        formatLibraryCount(prog.done),
                                        formatLibraryCount(prog.total),
                                    ),
                                    style = WallType.Caption,
                                    color = Wall.Text2,
                                )
                            }
                        }
                    }

                    for (row in orderedRows) {
                        if (!row.enabled) continue
                        if (row.rowId == HomeRowIds.UP_NEXT && upNextMergedIntoHero) continue
                        when (row.rowId) {
                            HomeRowIds.UP_NEXT -> if (libraryState.upNext.isNotEmpty()) {
                                item(HomeRowIds.UP_NEXT) {
                                    HomeUpNextStandaloneRow(
                                        entries = libraryState.upNext,
                                        tmdbClient = tmdbClient,
                                        sourceById = sourceById,
                                        rayLeaveCommitDelayMs = rayLeaveCommitDelayMs,
                                        onRowHoverChanged = onRowHoverChanged,
                                        onFlushRow = onFlushRow,
                                        onRowDispose = onRowDispose,
                                        onPlay = onPlayUpNext,
                                    )
                                }
                            }
                            HomeRowIds.RECENT -> if (libraryState.recent.isNotEmpty()) {
                                item(HomeRowIds.RECENT) {
                                    val scanProg = activeScanProgress
                                    HomeMergedPosterRow(
                                        rowId = HomeRowIds.RECENT,
                                        title = stringResource(R.string.home_section_recent),
                                        items = libraryState.recent,
                                        tmdbClient = tmdbClient,
                                        onTitleClick = null,
                                        trailingHeader = if (isScanning && activeScanSourceName != null) {
                                            {
                                                HomeScanProgressBadge(
                                                    sourceName = activeScanSourceName,
                                                    progress = scanProg,
                                                )
                                            }
                                        } else {
                                            null
                                        },
                                        rayLeaveCommitDelayMs = rayLeaveCommitDelayMs,
                                        onRowHoverChanged = onRowHoverChanged,
                                        onFlushRow = onFlushRow,
                                        onRowDispose = onRowDispose,
                                        onClickTitle = onOpenLibraryTitle,
                                    )
                                }
                            }
                            HomeRowIds.MOVIES -> if (libraryState.movies.isNotEmpty()) {
                                item(HomeRowIds.MOVIES) {
                                    HomeMergedPosterRow(
                                        rowId = HomeRowIds.MOVIES,
                                        title = stringResource(R.string.home_section_movies),
                                        items = libraryState.movies,
                                        tmdbClient = tmdbClient,
                                        onTitleClick = { onOpenLibraryTab(LibraryTab.MOVIES) },
                                        rayLeaveCommitDelayMs = rayLeaveCommitDelayMs,
                                        onRowHoverChanged = onRowHoverChanged,
                                        onFlushRow = onFlushRow,
                                        onRowDispose = onRowDispose,
                                        onClickTitle = onOpenLibraryTitle,
                                    )
                                }
                            }
                            HomeRowIds.SERIES -> if (libraryState.series.isNotEmpty()) {
                                item(HomeRowIds.SERIES) {
                                    HomeMergedPosterRow(
                                        rowId = HomeRowIds.SERIES,
                                        title = stringResource(R.string.home_section_series),
                                        items = libraryState.series,
                                        tmdbClient = tmdbClient,
                                        onTitleClick = { onOpenLibraryTab(LibraryTab.SERIES) },
                                        rayLeaveCommitDelayMs = rayLeaveCommitDelayMs,
                                        onRowHoverChanged = onRowHoverChanged,
                                        onFlushRow = onFlushRow,
                                        onRowDispose = onRowDispose,
                                        onClickTitle = onOpenLibraryTitle,
                                    )
                                }
                            }
                            HomeRowIds.FAVORITES -> if (libraryState.favorites.isNotEmpty()) {
                                item(HomeRowIds.FAVORITES) {
                                    HomeFavoritesRow(
                                        items = libraryState.favorites,
                                        tmdbClient = tmdbClient,
                                        sourceById = sourceById,
                                        lookupCachedPluginItem = lookupCachedPluginItem,
                                        rayLeaveCommitDelayMs = rayLeaveCommitDelayMs,
                                        onRowHoverChanged = onRowHoverChanged,
                                        onFlushRow = onFlushRow,
                                        onRowDispose = onRowDispose,
                                        onOpenLibraryTitle = onOpenLibraryTitle,
                                        onOpenPluginItem = onOpenPluginItem,
                                    )
                                }
                            }
                            HomeRowIds.OTHER -> if (libraryState.otherVideos.isNotEmpty()) {
                                item(HomeRowIds.OTHER) {
                                    HomeOtherVideosRow(
                                        files = libraryState.otherVideos,
                                        tmdbClient = tmdbClient,
                                        sourceNameFor = sourceNameFor,
                                        rayLeaveCommitDelayMs = rayLeaveCommitDelayMs,
                                        onRowHoverChanged = onRowHoverChanged,
                                        onFlushRow = onFlushRow,
                                        onRowDispose = onRowDispose,
                                        onTitleClick = { onOpenLibraryTab(LibraryTab.OTHER) },
                                        onPlay = onPlayOtherVideo,
                                    )
                                }
                            }
                            else -> {
                                val desc = shelfByRowId[row.rowId]
                                val src = desc?.let { sourceById(it.sourceId) }
                                if (desc != null && src != null && desc.shelf.items.isNotEmpty()) {
                                    item(desc.rowId) {
                                        PluginShelfRow(
                                            src = src,
                                            descriptor = desc,
                                            nowMs = nowMs,
                                            needsPermissionReconfirm = needsPermissionReconfirm(src),
                                            onOpenCategory = { onOpenPluginShelfCategory(desc) },
                                            onOpenItem = { item -> onOpenPluginItem(src, item) },
                                            onRetry = { onRetrySource(src.source.id) },
                                            errorActionButtons = errorActionButtons,
                                        )
                                    }
                                } else {
                                    loadingByFirstEnabledRowId[row.rowId]?.let { loadingSrc ->
                                        item("${loadingSrc.source.id}/loading") {
                                            HomePluginLoadingRow(sourceName = loadingSrc.source.name)
                                        }
                                    }
                                }
                            }
                        }
                    }

                    // Show skeleton rows at the bottom only for newly added plugin sources not yet in `home_rows`
                    for (src in unplacedLoadingSources) {
                        item("${src.source.id}/loading") {
                            HomePluginLoadingRow(sourceName = src.source.name)
                        }
                    }

                    // Surface uncached plugin source failures cleanly so user can retry or sign in
                    for ((src, error) in uncachedFailedPluginSources) {
                        item("${src.source.id}/failed") {
                            HomeFailedSourceRow(
                                src = src,
                                error = error,
                                needsPermissionReconfirm = needsPermissionReconfirm(src),
                                errorActionButtons = errorActionButtons,
                            )
                        }
                    }

                    if (lockedSources.isNotEmpty()) {
                        item("home-locked-sources") {
                            HomeLockedSourcesRow(
                                tiles = lockedSources,
                                onUnlock = { onUnlockSources(lockedSources.map { it.sourceId }) },
                            )
                        }
                    }

                    if (homeComputers.isNotEmpty()) {
                        item("home-computers") {
                            HomeComputersRow(
                                computers = homeComputers,
                                onOpenCast = onOpenCastTab,
                                onConnect = onConnectComputer,
                            )
                        }
                    }

                    item("edit-home-footer") {
                        HomeEditFooter(onOpenEditHome = onOpenEditHome)
                    }
                }
            }
        }
        navBar(scrolled || hero == null)
    }
}

@Composable
private fun HomeScanProgressBadge(sourceName: String, progress: ScanProgress) {
    Row(
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        BreathingDot(Wall.Text2)
        Text(
            text = stringResource(
                R.string.lib_scanning_progress,
                sourceName,
                formatLibraryCount(progress.done),
                formatLibraryCount(progress.total),
            ),
            style = WallType.Caption,
            color = Wall.Text2,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
        )
    }
}

@Composable
private fun HomeEditFooter(onOpenEditHome: () -> Unit) {
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .padding(top = 56.dp, bottom = 24.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        WallButton(
            text = stringResource(R.string.home_edit_btn),
            onClick = onOpenEditHome,
            icon = WallIcons.Sliders,
            kind = ButtonKind.Plain,
        )
        Text(
            text = stringResource(R.string.home_edit_sub),
            style = WallType.Caption,
            color = Wall.Text2,
        )
    }
}

@Composable
private fun AllRowsHiddenState(onOpenEditHome: () -> Unit) {
    Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
        Column(
            horizontalAlignment = Alignment.CenterHorizontally,
            verticalArrangement = Arrangement.spacedBy(18.dp),
        ) {
            Text(stringResource(R.string.home_all_rows_hidden), style = WallType.Head, color = Wall.Text)
            Text(stringResource(R.string.home_edit_sub), style = WallType.Body, color = Wall.Text2)
            WallButton(
                text = stringResource(R.string.home_edit_btn),
                onClick = onOpenEditHome,
                icon = WallIcons.Sliders,
                kind = ButtonKind.Primary,
            )
        }
    }
}

@Composable
private fun HomeComputersRow(
    computers: List<StreamingComputer>,
    onOpenCast: () -> Unit,
    onConnect: (StreamingComputer) -> Unit,
) {
    Column(Modifier.padding(top = 44.dp)) {
        SectionTitle(stringResource(R.string.stream_home_section_title), Modifier.padding(start = Wall.Margin)) {
            onOpenCast()
        }
        Spacer(Modifier.height(14.dp))
        val row = rememberLazyListState()
        LazyRow(
            state = row,
            flingBehavior = rememberSnapFlingBehavior(row),
            contentPadding = PaddingValues(horizontal = Wall.Margin, vertical = 12.dp),
            horizontalArrangement = Arrangement.spacedBy(24.dp),
        ) {
            items(computers.distinctBy { it.id }, key = { it.id }) { pc ->
                PcCard(
                    computer = pc,
                    onPrimaryClick = { onConnect(pc) },
                )
            }
        }
    }
}

@Composable
private fun HomeHeroBlock(
    hero: HomeHero,
    inlineUpNext: List<UpNextEntry>,
    tmdbClient: TmdbClient?,
    sourceById: (String) -> MediaSource?,
    sourceNameFor: (String) -> String,
    rayLeaveCommitDelayMs: Long,
    onRowHoverChanged: suspend (String, Boolean) -> Boolean,
    onFlushRow: suspend (String) -> Unit,
    onRowDispose: (String) -> Unit,
    onPlayUpNext: (UpNextEntry) -> Unit,
    onOpenUpNextDetail: (UpNextEntry) -> Unit,
    onOpenLibraryTitle: (String) -> Unit,
    onOpenPluginItem: (MediaSource, Item) -> Unit,
) {
    val blockHeight = if (inlineUpNext.isNotEmpty()) 700.dp else 448.dp
    val backdropHeight = if (inlineUpNext.isNotEmpty()) 560.dp else 448.dp

    Box(Modifier.fillMaxWidth().height(blockHeight)) {
        // Backdrop image + three directional scrims (`home.html`)
        when (hero) {
            is HomeHero.FromUpNext -> when (val e = hero.entry) {
                is UpNextEntry.LibraryWork -> {
                    val loc = e.title.backdropUrl ?: e.episodeMeta?.stillUrl ?: e.title.posterUrl
                    val kind = when {
                        e.title.backdropUrl != null -> MetaArtKind.BACKDROP
                        e.episodeMeta?.stillUrl != null -> MetaArtKind.STILL
                        else -> MetaArtKind.POSTER
                    }
                    MetaArtBox(
                        locator = loc,
                        kind = kind,
                        title = e.title.title,
                        year = e.title.year,
                        seedKey = e.titleKey,
                        tmdbClient = tmdbClient,
                        isLandscape = true,
                        showGeneratedText = false,
                        fallbackArtwork = localVideoFrameArtwork(e.file),
                        modifier = Modifier.fillMaxWidth().height(backdropHeight),
                    ) { HeroScrims() }
                }
                is UpNextEntry.OtherVideo -> {
                    MetaArtBox(
                        locator = null,
                        kind = MetaArtKind.BACKDROP,
                        title = e.file.parsedTitle.ifBlank { e.file.fileName },
                        year = e.file.parsedYear,
                        seedKey = "${e.file.sourceId}/${e.file.itemId}",
                        tmdbClient = tmdbClient,
                        isLandscape = true,
                        showGeneratedText = false,
                        fallbackArtwork = localVideoFrameArtwork(e.file),
                        modifier = Modifier.fillMaxWidth().height(backdropHeight),
                    ) { HeroScrims() }
                }
                is UpNextEntry.PluginItem -> {
                    val src = sourceById(e.sourceId)
                    CompositionLocalProvider(LocalMediaSource provides src) {
                        ArtBox(
                            art = e.entry.item.backdrop ?: e.entry.item.poster,
                            seed = e.entry.item.title,
                            size = Artworks.Size.BACKDROP,
                            modifier = Modifier.fillMaxWidth().height(backdropHeight),
                        ) { HeroScrims() }
                    }
                }
            }
            is HomeHero.FromLibraryCard -> {
                MetaArtBox(
                    locator = hero.card.posterUrl,
                    kind = MetaArtKind.POSTER,
                    title = hero.card.title,
                    year = hero.card.year,
                    seedKey = hero.card.titleKey,
                    tmdbClient = tmdbClient,
                    isLandscape = true,
                    showGeneratedText = false,
                    modifier = Modifier.fillMaxWidth().height(backdropHeight),
                ) { HeroScrims() }
            }
            is HomeHero.FromPluginItem -> {
                CompositionLocalProvider(LocalMediaSource provides hero.source) {
                    ArtBox(
                        art = hero.item.backdrop ?: hero.item.poster,
                        seed = hero.item.title,
                        size = Artworks.Size.BACKDROP,
                        modifier = Modifier.fillMaxWidth().height(backdropHeight),
                    ) { HeroScrims() }
                }
            }
        }

        // Hero text + CTA buttons
        Column(Modifier.offset(64.dp, 124.dp).width(660.dp)) {
            val topLine = heroTopLine(hero, sourceNameFor)
            if (topLine.isNotEmpty()) {
                Text(topLine, style = WallType.Caption, color = Wall.Text2, maxLines = 1, overflow = TextOverflow.Ellipsis)
            }
            val displayTitle = when (hero) {
                is HomeHero.FromUpNext -> upNextEntryTitle(hero.entry)
                is HomeHero.FromLibraryCard -> hero.card.title
                is HomeHero.FromPluginItem -> hero.item.title
            }
            Text(
                text = displayTitle,
                style = WallType.Display,
                maxLines = 2,
                overflow = TextOverflow.Ellipsis,
                modifier = Modifier.padding(top = 6.dp),
            )
            val metaLine = heroMetaLine(hero)
            if (metaLine.isNotEmpty()) {
                Text(
                    text = metaLine,
                    style = WallType.Caption,
                    color = Wall.Text2,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                    modifier = Modifier.padding(top = 12.dp),
                )
            }
            Row(Modifier.padding(top = 28.dp), horizontalArrangement = Arrangement.spacedBy(16.dp)) {
                when (hero) {
                    is HomeHero.FromUpNext -> {
                        val e = hero.entry
                        val primaryLabel = when {
                            e.kind == UpNextCardKind.RESUMABLE -> stringResource(R.string.home_action_resume)
                            e is UpNextEntry.LibraryWork && e.episodeNumber != null -> stringResource(
                                R.string.home_hero_play_ep,
                                formatUpNextEpisodeLabel(e.seasonNumber, e.episodeNumber, e.isCrossSeason),
                            )
                            else -> stringResource(R.string.home_action_play)
                        }
                        WallButton(
                            text = primaryLabel,
                            onClick = { onPlayUpNext(e) },
                            icon = WallIcons.Play,
                            kind = ButtonKind.Primary,
                        )
                        if (e !is UpNextEntry.OtherVideo) {
                            WallButton(
                                text = stringResource(R.string.home_action_detail),
                                onClick = { onOpenUpNextDetail(e) },
                            )
                        }
                    }
                    is HomeHero.FromLibraryCard -> {
                        WallButton(
                            text = stringResource(R.string.home_action_detail),
                            onClick = { onOpenLibraryTitle(hero.card.titleKey) },
                            kind = ButtonKind.Primary,
                        )
                    }
                    is HomeHero.FromPluginItem -> {
                        WallButton(
                            text = stringResource(R.string.home_action_detail),
                            onClick = { onOpenPluginItem(hero.source, hero.item) },
                            kind = ButtonKind.Primary,
                        )
                    }
                }
            }
        }

        // Default first-screen 「接下来看」 overlaid cleanly on the bottom fade of the Hero (`home.html#default`)
        if (inlineUpNext.isNotEmpty()) {
            SectionTitle(stringResource(R.string.home_section_upnext), Modifier.offset(64.dp, 424.dp))
            HomeUpNextLazyRow(
                entries = inlineUpNext,
                tmdbClient = tmdbClient,
                sourceById = sourceById,
                rayLeaveCommitDelayMs = rayLeaveCommitDelayMs,
                onRowHoverChanged = onRowHoverChanged,
                onFlushRow = onFlushRow,
                onRowDispose = onRowDispose,
                onPlay = onPlayUpNext,
                modifier = Modifier.offset(y = 466.dp).fillMaxWidth(),
            )
        }
    }
}

@Composable
private fun HeroScrims() {
    Box(
        Modifier
            .fillMaxSize()
            .background(
                Brush.horizontalGradient(
                    0f to Wall.Bg.copy(alpha = 0.88f),
                    0.34f to Wall.Bg.copy(alpha = 0.62f),
                    0.66f to Color.Transparent,
                ),
            ),
    )
    Box(
        Modifier
            .fillMaxSize(),
    ) {
        Box(
            Modifier
                .align(Alignment.BottomCenter)
                .fillMaxWidth()
                .fillMaxHeight(0.46f)
                .background(Brush.verticalGradient(listOf(Color.Transparent, Wall.Bg))),
        )
        Box(
            Modifier
                .fillMaxWidth()
                .height(170.dp)
                .background(Brush.verticalGradient(listOf(Wall.Bg.copy(alpha = 0.62f), Color.Transparent))),
        )
    }
}

@Composable
private fun heroTopLine(hero: HomeHero, sourceNameFor: (String) -> String): String = when (hero) {
    is HomeHero.FromUpNext -> when (val e = hero.entry) {
        is UpNextEntry.LibraryWork -> {
            val srcName = sourceNameFor(e.file.sourceId)
            if (e.kind == UpNextCardKind.RESUMABLE && e.progress != null) {
                stringResource(
                    R.string.home_hero_last_seen_from,
                    LibraryFormatting.formatTimestampHms(e.progress.positionMs),
                    srcName,
                )
            } else {
                val epLabel = formatUpNextEpisodeLabel(e.seasonNumber, e.episodeNumber, e.isCrossSeason)
                stringResource(R.string.home_hero_next_ep_from, epLabel, srcName)
            }
        }
        is UpNextEntry.OtherVideo -> stringResource(
            R.string.home_hero_last_seen_from,
            LibraryFormatting.formatTimestampHms(e.progress.positionMs),
            sourceNameFor(e.file.sourceId),
        )
        is UpNextEntry.PluginItem -> stringResource(
            R.string.home_hero_last_seen_from,
            LibraryFormatting.formatTimestampHms(e.entry.progress.positionMs),
            e.entry.sourceName,
        )
    }
    is HomeHero.FromLibraryCard -> stringResource(R.string.home_section_recent)
    is HomeHero.FromPluginItem -> stringResource(R.string.home_hero_recent_from, hero.source.source.name)
}

@Composable
private fun heroMetaLine(hero: HomeHero): String = when (hero) {
    is HomeHero.FromUpNext -> when (val e = hero.entry) {
        is UpNextEntry.LibraryWork -> {
            val parts = ArrayList<String>(4)
            e.title.year?.takeIf { it > 0 }?.let { parts += it.toString() }
            LibraryFormatting.parseGenres(e.title.genres).firstOrNull()?.let { parts += it }
            LibraryRating.displayRating(e.title)?.let { r ->
                parts += stringResource(R.string.lib_detail_tmdb_rating, r)
            }
            val epName = e.episodeMeta?.name
            if (e.kind == UpNextCardKind.RESUMABLE && e.progress != null) {
                parts += stringResource(R.string.home_hero_remaining_min, minutesLeft(e.progress.remainingMs))
            } else if (!epName.isNullOrBlank()) {
                parts += epName
            }
            parts.joinToString(" · ")
        }
        is UpNextEntry.OtherVideo -> stringResource(
            R.string.home_hero_remaining_min,
            minutesLeft(e.progress.remainingMs),
        )
        is UpNextEntry.PluginItem -> listOfNotNull(
            e.entry.item.subtitle?.takeIf { it.isNotBlank() },
            stringResource(R.string.home_hero_remaining_min, minutesLeft(e.entry.progress.remainingMs)),
        ).joinToString(" · ")
    }
    is HomeHero.FromLibraryCard -> {
        val parts = ArrayList<String>(3)
        hero.card.year?.takeIf { it > 0 }?.let { parts += it.toString() }
        LibraryRating.displayRating(hero.card)?.let { r ->
            parts += stringResource(R.string.lib_detail_tmdb_rating, r)
        }
        parts.joinToString(" · ")
    }
    is HomeHero.FromPluginItem -> listOfNotNull(
        hero.item.subtitle?.takeIf { it.isNotBlank() },
        hero.item.durationMs?.let { formatDuration(it) },
    ).joinToString(" · ")
}

private fun upNextEntryTitle(entry: UpNextEntry): String = when (entry) {
    is UpNextEntry.LibraryWork -> entry.title.title
    is UpNextEntry.OtherVideo -> entry.file.parsedTitle.ifBlank { entry.file.fileName }
    is UpNextEntry.PluginItem -> entry.entry.item.title
}

@Composable
private fun formatUpNextEpisodeLabel(seasonNumber: Int?, episodeNumber: Int?, isCrossSeason: Boolean): String {
    val ep = episodeNumber ?: return ""
    val s = seasonNumber ?: 1
    return if (isCrossSeason) {
        stringResource(R.string.home_upnext_ep_cross_season, s, ep)
    } else {
        stringResource(R.string.home_upnext_ep_same_season, ep)
    }
}

@Composable
private fun RowRayHoverEffect(
    rowId: String,
    hoveredKeys: Map<String, Boolean>,
    rayLeaveCommitDelayMs: Long,
    onRowHoverChanged: suspend (String, Boolean) -> Boolean,
    onFlushRow: suspend (String) -> Unit,
    onRowDispose: (String) -> Unit,
) {
    val rowHovered by remember(hoveredKeys) { derivedStateOf { hoveredKeys.values.any { it } } }
    val currentHoverCb by rememberUpdatedState(onRowHoverChanged)
    val currentFlushCb by rememberUpdatedState(onFlushRow)
    val currentDisposeCb by rememberUpdatedState(onRowDispose)
    LaunchedEffect(rowId, rowHovered) {
        val shouldFlush = currentHoverCb(rowId, rowHovered)
        if (!rowHovered && shouldFlush) {
            delay(rayLeaveCommitDelayMs)
            currentFlushCb(rowId)
        }
    }
    DisposableEffect(rowId) {
        onDispose {
            currentDisposeCb(rowId)
        }
    }
}

@Composable
private fun HomeUpNextStandaloneRow(
    entries: List<UpNextEntry>,
    tmdbClient: TmdbClient?,
    sourceById: (String) -> MediaSource?,
    rayLeaveCommitDelayMs: Long,
    onRowHoverChanged: suspend (String, Boolean) -> Boolean,
    onFlushRow: suspend (String) -> Unit,
    onRowDispose: (String) -> Unit,
    onPlay: (UpNextEntry) -> Unit,
) {
    Column(Modifier.padding(top = 44.dp)) {
        SectionTitle(stringResource(R.string.home_section_upnext), Modifier.padding(start = Wall.Margin))
        HomeUpNextLazyRow(
            entries = entries,
            tmdbClient = tmdbClient,
            sourceById = sourceById,
            rayLeaveCommitDelayMs = rayLeaveCommitDelayMs,
            onRowHoverChanged = onRowHoverChanged,
            onFlushRow = onFlushRow,
            onRowDispose = onRowDispose,
            onPlay = onPlay,
            modifier = Modifier.fillMaxWidth(),
        )
    }
}

@Composable
private fun HomeUpNextLazyRow(
    entries: List<UpNextEntry>,
    tmdbClient: TmdbClient?,
    sourceById: (String) -> MediaSource?,
    rayLeaveCommitDelayMs: Long,
    onRowHoverChanged: suspend (String, Boolean) -> Boolean,
    onFlushRow: suspend (String) -> Unit,
    onRowDispose: (String) -> Unit,
    onPlay: (UpNextEntry) -> Unit,
    modifier: Modifier = Modifier,
) {
    val deduped = remember(entries) { entries.distinctBy { it.stableKey } }
    val hoveredKeys = remember { mutableStateMapOf<String, Boolean>() }
    RowRayHoverEffect(HomeRowIds.UP_NEXT, hoveredKeys, rayLeaveCommitDelayMs, onRowHoverChanged, onFlushRow, onRowDispose)

    val rowState = rememberLazyListState()
    LazyRow(
        modifier = modifier,
        state = rowState,
        flingBehavior = rememberSnapFlingBehavior(rowState),
        contentPadding = PaddingValues(horizontal = Wall.Margin, vertical = 16.dp),
        horizontalArrangement = Arrangement.spacedBy(24.dp),
    ) {
        items(deduped, key = { it.stableKey }) { entry ->
            HomeUpNextCard(
                entry = entry,
                tmdbClient = tmdbClient,
                pluginSource = if (entry is UpNextEntry.PluginItem) sourceById(entry.sourceId) else null,
                onHoverChanged = { hovered ->
                    if (hovered) hoveredKeys[entry.stableKey] = true
                    else hoveredKeys.remove(entry.stableKey)
                },
                onClick = { onPlay(entry) },
            )
        }
    }
}

private val HomeCardShape = RoundedCornerShape(Wall.RadiusPoster)

/**
 * 16:9 264dp 「接下来看」 card (`home.html#default`):
 * - Resumable: 6dp amber progress bar + `剩 N 分钟`.
 * - Next Episode: `下一集` badge chip, NO progress bar, `第 N 集` (or cross-season `第 X 季第 Y 集`).
 * - Hover scales 1.06 + shows center play glyph; clicking plays directly.
 */
@Composable
internal fun HomeUpNextCard(
    entry: UpNextEntry,
    tmdbClient: TmdbClient?,
    pluginSource: MediaSource?,
    onHoverChanged: (Boolean) -> Unit,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
) {
    val interaction = remember { MutableInteractionSource() }
    val hovered by rememberRayHover(interaction)
    val currentOnHover by rememberUpdatedState(onHoverChanged)
    LaunchedEffect(hovered) { currentOnHover(hovered) }
    DisposableEffect(entry.stableKey) { onDispose { currentOnHover(false) } }

    val scale by animateFloatAsState(
        targetValue = if (hovered) 1.06f else 1f,
        animationSpec = tween(140, easing = Wall.Ease),
        label = "upnext-scale",
    )
    val title = upNextEntryTitle(entry)
    val metaText = when (entry) {
        is UpNextEntry.LibraryWork -> when {
            entry.kind == UpNextCardKind.NEXT_EPISODE ->
                formatUpNextEpisodeLabel(entry.seasonNumber, entry.episodeNumber, entry.isCrossSeason)
            entry.progress != null ->
                stringResource(R.string.home_continue_left_min, minutesLeft(entry.progress.remainingMs))
            else -> ""
        }
        is UpNextEntry.OtherVideo ->
            stringResource(R.string.home_continue_left_min, minutesLeft(entry.progress.remainingMs))
        is UpNextEntry.PluginItem ->
            stringResource(R.string.home_continue_left_min, minutesLeft(entry.entry.progress.remainingMs))
    }
    val progressFraction: Float? = when (entry) {
        is UpNextEntry.LibraryWork -> if (entry.kind == UpNextCardKind.RESUMABLE && entry.progress != null) {
            (entry.progress.positionMs.toFloat() / entry.progress.durationMs.coerceAtLeast(1L)).coerceIn(0.02f, 1f)
        } else {
            null
        }
        is UpNextEntry.OtherVideo ->
            (entry.progress.positionMs.toFloat() / entry.progress.durationMs.coerceAtLeast(1L)).coerceIn(0.02f, 1f)
        is UpNextEntry.PluginItem ->
            (entry.entry.progress.positionMs.toFloat() / entry.entry.progress.durationMs.coerceAtLeast(1L)).coerceIn(0.02f, 1f)
    }

    val cardModifier = Modifier
        .fillMaxWidth()
        .aspectRatio(16f / 9f)
        .zIndex(if (scale > 1f) 1f else 0f)
        .graphicsLayer {
            scaleX = scale
            scaleY = scale
            shadowElevation = (scale - 1f) / 0.06f * 24.dp.toPx()
            shape = HomeCardShape
            clip = true
        }

    Column(
        modifier
            .width(264.dp)
            .semantics { contentDescription = "$title $metaText".trim() }
            .ray(interaction, onClick),
    ) {
        val overlay: @Composable androidx.compose.foundation.layout.BoxScope.() -> Unit = {
            if (entry.kind == UpNextCardKind.NEXT_EPISODE) {
                Box(
                    modifier = Modifier
                        .align(Alignment.BottomStart)
                        .padding(start = 12.dp, bottom = 12.dp)
                        .height(36.dp)
                        .clip(RoundedCornerShape(10.dp))
                        .background(Color(0xBD0E0F12))
                        .padding(horizontal = 12.dp),
                    contentAlignment = Alignment.Center,
                ) {
                    Text(
                        text = stringResource(R.string.home_upnext_badge_next),
                        style = WallType.Caption.copy(fontWeight = FontWeight.SemiBold),
                        color = Wall.Text,
                        maxLines = 1,
                    )
                }
            } else if (progressFraction != null) {
                Box(
                    Modifier
                        .align(Alignment.BottomCenter)
                        .padding(start = 14.dp, end = 14.dp, bottom = 12.dp)
                        .fillMaxWidth()
                        .height(6.dp)
                        .clip(RoundedCornerShape(3.dp))
                        .background(Color(0x990E0F12)),
                ) {
                    Box(
                        Modifier
                            .fillMaxHeight()
                            .fillMaxWidth(progressFraction)
                            .clip(RoundedCornerShape(3.dp))
                            .background(Wall.Accent),
                    )
                }
            }
            androidx.compose.animation.AnimatedVisibility(
                visible = hovered,
                modifier = Modifier.align(Alignment.Center),
                enter = fadeIn(tween(140)),
                exit = fadeOut(tween(140)),
            ) {
                Box(
                    Modifier.size(64.dp).clip(CircleShape).background(Color(0xEBECECEE)),
                    contentAlignment = Alignment.Center,
                ) {
                    Icon(WallIcons.Play, null, Modifier.size(28.dp).offset(x = 2.dp), tint = Wall.Bg)
                }
            }
        }

        when (entry) {
            is UpNextEntry.LibraryWork -> {
                val loc = entry.episodeMeta?.stillUrl ?: entry.title.backdropUrl ?: entry.title.posterUrl
                val kind = when {
                    entry.episodeMeta?.stillUrl != null -> MetaArtKind.STILL
                    entry.title.backdropUrl != null -> MetaArtKind.BACKDROP
                    else -> MetaArtKind.POSTER
                }
                MetaArtBox(
                    locator = loc,
                    kind = kind,
                    title = title,
                    year = entry.title.year,
                    seedKey = entry.titleKey,
                    tmdbClient = tmdbClient,
                    isLandscape = true,
                    showGeneratedText = false,
                    fallbackArtwork = localVideoFrameArtwork(entry.file),
                    modifier = cardModifier,
                    content = overlay,
                )
            }
            is UpNextEntry.OtherVideo -> {
                MetaArtBox(
                    locator = null,
                    kind = MetaArtKind.STILL,
                    title = title,
                    year = entry.file.parsedYear,
                    seedKey = "${entry.file.sourceId}/${entry.file.itemId}",
                    tmdbClient = tmdbClient,
                    isLandscape = true,
                    showGeneratedText = false,
                    fallbackArtwork = localVideoFrameArtwork(entry.file),
                    modifier = cardModifier,
                    content = overlay,
                )
            }
            is UpNextEntry.PluginItem -> {
                CompositionLocalProvider(LocalMediaSource provides pluginSource) {
                    ArtBox(
                        art = entry.artwork,
                        seed = title,
                        size = Artworks.Size.CARD,
                        modifier = cardModifier,
                        content = overlay,
                    )
                }
            }
        }

        Row(
            modifier = Modifier.padding(top = 14.dp),
            horizontalArrangement = Arrangement.spacedBy(12.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(
                text = title,
                style = WallType.Caption.copy(fontWeight = FontWeight.SemiBold),
                color = Wall.Text,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                modifier = Modifier.weight(1f, fill = false),
            )
            if (metaText.isNotEmpty()) {
                Text(
                    text = metaText,
                    style = WallType.Caption,
                    color = Wall.Text2,
                    maxLines = 1,
                )
            }
        }
    }
}

@Composable
private fun HomeMergedPosterRow(
    rowId: String,
    title: String,
    items: List<LibraryTitleCardRow>,
    tmdbClient: TmdbClient?,
    onTitleClick: (() -> Unit)?,
    trailingHeader: (@Composable () -> Unit)? = null,
    rayLeaveCommitDelayMs: Long,
    onRowHoverChanged: suspend (String, Boolean) -> Boolean,
    onFlushRow: suspend (String) -> Unit,
    onRowDispose: (String) -> Unit,
    onClickTitle: (String) -> Unit,
) {
    val deduped = remember(items) { items.distinctBy { it.titleKey } }
    val hoveredKeys = remember(rowId) { mutableStateMapOf<String, Boolean>() }
    RowRayHoverEffect(rowId, hoveredKeys, rayLeaveCommitDelayMs, onRowHoverChanged, onFlushRow, onRowDispose)

    Column(Modifier.padding(top = 36.dp)) {
        Row(
            modifier = Modifier.padding(horizontal = Wall.Margin),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(24.dp),
        ) {
            SectionTitle(title, onClick = onTitleClick)
            trailingHeader?.invoke()
        }
        val rowState = rememberLazyListState()
        LazyRow(
            state = rowState,
            flingBehavior = rememberSnapFlingBehavior(rowState),
            contentPadding = PaddingValues(horizontal = Wall.Margin, vertical = 16.dp),
            horizontalArrangement = Arrangement.spacedBy(24.dp),
        ) {
            items(deduped, key = { it.titleKey }) { card ->
                LibraryPosterCard(
                    title = card.title,
                    year = card.year,
                    titleKey = card.titleKey,
                    posterUrl = card.posterUrl,
                    tmdbClient = tmdbClient,
                    width = 168.dp,
                    height = 252.dp,
                    onHoverChanged = { hovered ->
                        if (hovered) hoveredKeys[card.titleKey] = true
                        else hoveredKeys.remove(card.titleKey)
                    },
                    onClick = { onClickTitle(card.titleKey) },
                )
            }
        }
    }
}

@Composable
private fun HomeFavoritesRow(
    items: List<HomeFavoriteRow>,
    tmdbClient: TmdbClient?,
    sourceById: (String) -> MediaSource?,
    lookupCachedPluginItem: (String, String) -> Item?,
    rayLeaveCommitDelayMs: Long,
    onRowHoverChanged: suspend (String, Boolean) -> Boolean,
    onFlushRow: suspend (String) -> Unit,
    onRowDispose: (String) -> Unit,
    onOpenLibraryTitle: (String) -> Unit,
    onOpenPluginItem: (MediaSource, Item) -> Unit,
) {
    val deduped = remember(items) { items.distinctBy { it.titleKey } }
    val hoveredKeys = remember { mutableStateMapOf<String, Boolean>() }
    RowRayHoverEffect(HomeRowIds.FAVORITES, hoveredKeys, rayLeaveCommitDelayMs, onRowHoverChanged, onFlushRow, onRowDispose)

    Column(Modifier.padding(top = 36.dp)) {
        SectionTitle(stringResource(R.string.home_section_favorites), Modifier.padding(start = Wall.Margin))
        val rowState = rememberLazyListState()
        LazyRow(
            state = rowState,
            flingBehavior = rememberSnapFlingBehavior(rowState),
            contentPadding = PaddingValues(horizontal = Wall.Margin, vertical = 16.dp),
            horizontalArrangement = Arrangement.spacedBy(24.dp),
        ) {
            items(deduped, key = { it.titleKey }) { fav ->
                val pluginPair = remember(fav.titleKey) { PluginFavoriteKey.decode(fav.titleKey) }
                if (pluginPair != null) {
                    val (sourceId, itemId) = pluginPair
                    val src = sourceById(sourceId)
                    if (src != null) {
                        val cached = remember(sourceId, itemId, fav.posterUrl) {
                            lookupCachedPluginItem(sourceId, itemId)
                        }
                        val art = cached?.poster ?: cached?.thumb ?: fav.posterUrl?.let { url ->
                            Artwork(
                                url = url,
                                cacheKey = "fav:$sourceId:$itemId",
                                sourceKind = SourceKind.PLUGIN,
                            )
                        }
                        val fallbackItem = cached ?: Item(
                            id = itemId,
                            kind = if (fav.kind == TitleKind.SERIES.name) ItemKind.SERIES else ItemKind.MOVIE,
                            title = fav.title,
                            year = fav.year,
                            poster = art,
                            favorite = true,
                        )
                        CompositionLocalProvider(LocalMediaSource provides src) {
                            Poster(
                                title = fav.title,
                                art = art,
                                onClick = { onOpenPluginItem(src, fallbackItem) },
                                width = 168.dp,
                                height = 252.dp,
                                onHoverChanged = { hovered ->
                                    if (hovered) hoveredKeys[fav.titleKey] = true
                                    else hoveredKeys.remove(fav.titleKey)
                                },
                            )
                        }
                    }
                } else {
                    LibraryPosterCard(
                        title = fav.title,
                        year = fav.year,
                        titleKey = fav.titleKey,
                        posterUrl = fav.posterUrl,
                        tmdbClient = tmdbClient,
                        width = 168.dp,
                        height = 252.dp,
                        onHoverChanged = { hovered ->
                            if (hovered) hoveredKeys[fav.titleKey] = true
                            else hoveredKeys.remove(fav.titleKey)
                        },
                        onClick = { onOpenLibraryTitle(fav.titleKey) },
                    )
                }
            }
        }
    }
}

@Composable
private fun HomeOtherVideosRow(
    files: List<LibraryFileEntity>,
    tmdbClient: TmdbClient?,
    sourceNameFor: (String) -> String,
    rayLeaveCommitDelayMs: Long,
    onRowHoverChanged: suspend (String, Boolean) -> Boolean,
    onFlushRow: suspend (String) -> Unit,
    onRowDispose: (String) -> Unit,
    onTitleClick: () -> Unit,
    onPlay: (LibraryFileEntity) -> Unit,
) {
    val deduped = remember(files) { files.distinctBy { "${it.sourceId}\u0000${it.itemId}" } }
    val hoveredKeys = remember { mutableStateMapOf<String, Boolean>() }
    RowRayHoverEffect(HomeRowIds.OTHER, hoveredKeys, rayLeaveCommitDelayMs, onRowHoverChanged, onFlushRow, onRowDispose)

    Column(Modifier.padding(top = 36.dp)) {
        SectionTitle(
            text = stringResource(R.string.home_section_other),
            modifier = Modifier.padding(start = Wall.Margin),
            onClick = onTitleClick,
        )
        val rowState = rememberLazyListState()
        LazyRow(
            state = rowState,
            flingBehavior = rememberSnapFlingBehavior(rowState),
            contentPadding = PaddingValues(horizontal = Wall.Margin, vertical = 16.dp),
            horizontalArrangement = Arrangement.spacedBy(24.dp),
        ) {
            items(deduped, key = { "${it.sourceId}\u0000${it.itemId}" }) { file ->
                val compositeKey = "${file.sourceId}\u0000${file.itemId}"
                val title = file.parsedTitle.ifBlank { file.fileName }
                val durText = file.durationMs?.takeIf { it > 0L }?.let { formatDuration(it) }
                val subLine = listOfNotNull(sourceNameFor(file.sourceId), durText).joinToString(" · ")
                val interaction = remember { MutableInteractionSource() }
                val hovered by rememberRayHover(interaction)
                LaunchedEffect(hovered) {
                    if (hovered) hoveredKeys[compositeKey] = true
                    else hoveredKeys.remove(compositeKey)
                }
                DisposableEffect(compositeKey) { onDispose { hoveredKeys.remove(compositeKey) } }
                val scale by animateFloatAsState(
                    targetValue = if (hovered) 1.06f else 1f,
                    animationSpec = tween(140, easing = Wall.Ease),
                    label = "home-other-scale",
                )
                Column(
                    modifier = Modifier
                        .width(264.dp)
                        .ray(interaction) { onPlay(file) },
                ) {
                    MetaArtBox(
                        locator = null,
                        kind = MetaArtKind.STILL,
                        title = title,
                        year = file.parsedYear,
                        seedKey = "${file.sourceId}/${file.itemId}",
                        tmdbClient = tmdbClient,
                        isLandscape = true,
                        showGeneratedText = false,
                        fallbackArtwork = localVideoFrameArtwork(file),
                        modifier = Modifier
                            .fillMaxWidth()
                            .aspectRatio(16f / 9f)
                            .zIndex(if (scale > 1f) 1f else 0f)
                            .graphicsLayer {
                                scaleX = scale
                                scaleY = scale
                                shadowElevation = (scale - 1f) / 0.06f * 24.dp.toPx()
                                shape = HomeCardShape
                                clip = true
                            },
                    ) {
                        androidx.compose.animation.AnimatedVisibility(
                            visible = hovered,
                            modifier = Modifier.align(Alignment.Center),
                            enter = fadeIn(tween(140)),
                            exit = fadeOut(tween(140)),
                        ) {
                            Box(
                                Modifier.size(64.dp).clip(CircleShape).background(Color(0xEBECECEE)),
                                contentAlignment = Alignment.Center,
                            ) {
                                Icon(WallIcons.Play, null, Modifier.size(28.dp).offset(x = 2.dp), tint = Wall.Bg)
                            }
                        }
                    }
                    Text(
                        text = title,
                        style = WallType.Caption.copy(fontWeight = FontWeight.SemiBold),
                        color = Wall.Text,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                        modifier = Modifier.padding(top = 12.dp),
                    )
                    if (subLine.isNotEmpty()) {
                        Text(
                            text = subLine,
                            style = WallType.Caption,
                            color = Wall.Text2,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun PluginShelfRow(
    src: MediaSource,
    descriptor: PluginShelfDescriptor,
    nowMs: Long,
    needsPermissionReconfirm: Boolean,
    onOpenCategory: () -> Unit,
    onOpenItem: (Item) -> Unit,
    onRetry: () -> Unit,
    errorActionButtons: @Composable (SourceErrorPresentation, MediaSource, Boolean) -> Unit,
) {
    val isOfflineCached = descriptor.failure != null
    val title = descriptor.displayTitle
    val cachedNotice = if (isOfflineCached) {
        val elapsedMin = descriptor.cachedAtMs?.let { ((nowMs - it).coerceAtLeast(0L) / 60_000L).toInt() } ?: 0
        when {
            elapsedMin >= 60 -> stringResource(R.string.home_source_cached_hour, src.source.name, elapsedMin / 60)
            elapsedMin >= 1 -> stringResource(R.string.home_source_cached_min, src.source.name, elapsedMin)
            else -> stringResource(R.string.home_source_cached_just_now, src.source.name)
        }
    } else {
        null
    }

    CompositionLocalProvider(LocalMediaSource provides src) {
        Column(Modifier.padding(top = 36.dp)) {
            Row(
                modifier = Modifier.padding(horizontal = Wall.Margin),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(20.dp),
            ) {
                SectionTitle(
                    text = title,
                    onClick = if (isOfflineCached) null else onOpenCategory,
                )
                if (isOfflineCached && cachedNotice != null) {
                    Notice(cachedNotice, WallIcons.Alert, danger = true)
                    if (descriptor.failure is SourceNeedsAuthException || needsPermissionReconfirm) {
                        val presentation = rememberErrorPresentation(
                            error = descriptor.failure,
                            source = src,
                            needsPermissionReconfirm = needsPermissionReconfirm,
                        )
                        errorActionButtons(presentation, src, true)
                    } else {
                        WallButton(
                            text = stringResource(R.string.action_retry),
                            onClick = onRetry,
                            icon = WallIcons.Refresh,
                            small = true,
                        )
                    }
                }
            }
            val row = rememberLazyListState()
            LazyRow(
                state = row,
                flingBehavior = rememberSnapFlingBehavior(row),
                contentPadding = PaddingValues(horizontal = Wall.Margin, vertical = 16.dp),
                horizontalArrangement = Arrangement.spacedBy(24.dp),
            ) {
                items(descriptor.shelf.items.distinctBy { it.id }, key = { it.id }) { item ->
                    if (item.isFolder) {
                        val caption = item.childCount?.let { stringResource(R.string.home_folder_count, it) }
                            ?: stringResource(R.string.home_folder_label)
                        FolderTile(
                            title = item.title,
                            caption = caption,
                            previews = item.previews.ifEmpty { listOfNotNull(item.poster, item.thumb) },
                            onClick = { onOpenItem(item) },
                            modifier = Modifier
                                .size(168.dp, 252.dp)
                                .graphicsLayer { alpha = if (isOfflineCached) 0.4f else 1f },
                        )
                    } else {
                        Poster(
                            title = item.title,
                            art = item.poster ?: item.thumb ?: item.backdrop,
                            onClick = { onOpenItem(item) },
                            dim = isOfflineCached,
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun HomePluginLoadingRow(sourceName: String) {
    Column(Modifier.padding(top = 36.dp)) {
        SectionTitle(sourceName, Modifier.padding(start = Wall.Margin))
        Row(
            modifier = Modifier.padding(horizontal = Wall.Margin, vertical = 16.dp),
            horizontalArrangement = Arrangement.spacedBy(24.dp),
        ) {
            repeat(5) {
                Skeleton(Modifier.size(168.dp, 252.dp), radius = Wall.RadiusPoster)
            }
        }
    }
}

@Composable
private fun HomeFailedSourceRow(
    src: MediaSource,
    error: Throwable,
    needsPermissionReconfirm: Boolean,
    errorActionButtons: @Composable (SourceErrorPresentation, MediaSource, Boolean) -> Unit,
) {
    val presentation = rememberErrorPresentation(
        error = error,
        source = src,
        needsPermissionReconfirm = needsPermissionReconfirm,
    )
    Row(
        Modifier.padding(start = Wall.Margin, end = Wall.Margin, top = 44.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(20.dp),
    ) {
        SectionTitle(src.source.name)
        Notice(presentation.message, danger = presentation.danger)
        errorActionButtons(presentation, src, true)
    }
}

@Composable
private fun HomeSkeleton() {
    Box(Modifier.fillMaxSize()) {
        Skeleton(Modifier.offset(64.dp, 134.dp).size(220.dp, 26.dp))
        Skeleton(Modifier.offset(64.dp, 178.dp).size(300.dp, 62.dp))
        Skeleton(Modifier.offset(64.dp, 256.dp).size(340.dp, 26.dp))
        Skeleton(Modifier.offset(64.dp, 312.dp).size(236.dp, 64.dp), 16.dp)
        Skeleton(Modifier.offset(316.dp, 312.dp).size(120.dp, 64.dp), 16.dp)
        Skeleton(Modifier.offset(64.dp, 430.dp).size(160.dp, 32.dp))
        for (i in 0 until 5) {
            Skeleton(Modifier.offset((64 + i * 288).dp, 482.dp).size(264.dp, 149.dp), 14.dp)
            Skeleton(Modifier.offset((64 + i * 288).dp, 647.dp).size(150.dp, 26.dp))
        }
    }
}

@Composable
private fun HomeEmptyState(
    foundWebDav: String?,
    onEditWebDav: (String?) -> Unit,
    onRequestStorage: () -> Unit,
    onOpenCast: () -> Unit,
) {
    val storage = LocalVideoSource.hasPermission(LocalContext.current)
    Box(Modifier.fillMaxSize()) {
        Column(
            Modifier.fillMaxWidth().padding(horizontal = Wall.Margin).offset(y = 148.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            Text(stringResource(R.string.home_empty_title), style = WallType.Title, textAlign = TextAlign.Center)
            Text(
                stringResource(R.string.home_empty_body),
                style = WallType.Body,
                color = Wall.Text2,
                textAlign = TextAlign.Center,
                modifier = Modifier.padding(top = 12.dp),
            )
        }
        Row(Modifier.offset(88.dp, 318.dp), horizontalArrangement = Arrangement.spacedBy(24.dp)) {
            OptionTile(
                stringResource(R.string.home_empty_webdav_title),
                foundWebDav?.let { stringResource(R.string.home_empty_webdav_found, it.substringAfter("://")) }
                    ?: stringResource(R.string.home_empty_webdav_sub),
                WallIcons.Server,
                { onEditWebDav(foundWebDav) },
                Modifier.size(352.dp, 216.dp),
            )
            OptionTile(
                stringResource(R.string.home_empty_local_title),
                stringResource(if (storage) R.string.home_empty_local_ready else R.string.home_empty_local_perm),
                WallIcons.Headset,
                { if (!storage) onRequestStorage() },
                Modifier.size(352.dp, 216.dp),
            )
            OptionTile(
                stringResource(R.string.home_empty_cast_title),
                stringResource(R.string.home_empty_cast_sub),
                WallIcons.Cast,
                onOpenCast,
                Modifier.size(352.dp, 216.dp),
                enabled = true,
            )
        }
    }
}
