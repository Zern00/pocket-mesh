package dev.pocketscene.app.rendering

import android.content.Context
import android.os.Handler
import android.os.HandlerThread
import android.os.SystemClock
import android.view.SurfaceHolder
import android.view.SurfaceView
import dev.pocketscene.app.contracts.Backend
import dev.pocketscene.app.contracts.FrameToken
import dev.pocketscene.app.contracts.Inspector
import dev.pocketscene.app.contracts.ModelInfo
import dev.pocketscene.app.contracts.ModelSource
import dev.pocketscene.app.contracts.OverlayPin
import dev.pocketscene.app.contracts.PickRequest
import dev.pocketscene.app.contracts.PickResult
import dev.pocketscene.app.contracts.PreviewPack
import dev.pocketscene.app.contracts.RenderOutput
import dev.pocketscene.app.contracts.RenderSettings
import dev.pocketscene.app.contracts.RendererState
import java.io.File
import java.io.IOException
import java.util.UUID
import java.util.concurrent.CountDownLatch
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.Job
import kotlinx.coroutines.android.asCoroutineDispatcher
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.job
import kotlinx.coroutines.withContext

internal class NativeRendererView(context: Context) : SurfaceView(context), SurfaceHolder.Callback, Inspector {
    private val rendererState = MutableStateFlow(RendererState())
    override val state = rendererState.asStateFlow()
    private val frameToken = MutableStateFlow<FrameToken?>(null)
    override val currentFrame = frameToken.asStateFlow()

    private class Opening(val path: String, val versionId: UUID?, val caller: Job) {
        val completion = CompletableDeferred<Unit>()
        var started = false
    }

    private val thread = HandlerThread("PocketScene Render").apply { start() }
    private val worker = Handler(thread.looper)
    private val dispatcher = worker.asCoroutineDispatcher()
    private var generation = 0L
    private var released = false

    // These fields belong to the render thread.
    private var session = 0L
    private val pipelineCache = PipelineCacheFile(context.codeCacheDir)
    private var cacheDirty = false
    private var attached = false
    private var active = false
    private var opening: Opening? = null
    private var restoring = false
    private var viewGeneration = 0L
    private var frameNumber = 0L
    private var spinning = false
    private var count = 1
    private var settings = RenderSettings()
    private var angle = 0f
    private var previous = 0L
    private var currentGeneration = 0L
    private var dirty = true

    private fun invalidateFrame() {
        frameToken.value = null
        viewGeneration++
        dirty = true
    }

    private fun stopOpening(error: IOException? = null) {
        val request = opening ?: return
        opening = null
        if (request.started) NativeRenderer.cancelImport(session)
        rendererState.value = state.value.copy(loading = false)
        dirty = true
        if (error == null) request.completion.cancel() else request.completion.completeExceptionally(error)
    }

    private fun unavailable() {
        attached = false
        invalidateFrame()
        rendererState.value = state.value.copy(backend = null, hdr = false, unavailable = true)
        stopOpening(IOException("Renderer unavailable"))
    }

    private fun advanceImport() {
        val request = opening
        if (request != null) {
            if (!request.caller.isActive) return stopOpening()
            if (!request.started) {
                if (!NativeRenderer.openModel(session, request.path)) {
                    return stopOpening(IOException("Cannot start model import"))
                }
                request.started = true
            }
        } else if (state.value.model == null) {
            return
        }
        // Preview also restarts its active import when the native device is restored.
        when (NativeRenderer.pollModel(session)) {
            1 -> if (request == null && !restoring) {
                restoring = true
                invalidateFrame()
                rendererState.value = state.value.copy(loading = true)
            }
            2 -> if (request != null || restoring) {
                val stats = NativeRenderer.modelStats(session)
                val model = ModelInfo(
                    stats[0].toInt(), stats[1].toInt(), stats[2].toInt(), stats[3],
                    stats[4].toInt(), stats[5].toInt(), stats[6],
                )
                invalidateFrame()
                val version = if (request != null) request.versionId else state.value.versionId
                rendererState.value = state.value.copy(loading = false, model = model, versionId = version)
                opening = null
                restoring = false
                request?.completion?.complete(Unit)
            }
            -1 -> if (request != null) {
                stopOpening(IOException("Model import failed"))
            } else if (restoring) {
                restoring = false
                rendererState.value = state.value.copy(loading = false, model = null, versionId = null)
                unavailable()
            }
        }
    }

    private val frame = object : Runnable {
        override fun run() {
            if (attached && active) advanceImport()
            if (attached && active && (dirty || spinning)) {
                val now = SystemClock.uptimeMillis()
                if (spinning && previous != 0L) angle += (now - previous).coerceAtMost(100) * 0.00035f
                previous = now
                val output = when (settings.output) {
                    RenderOutput.SHADED -> 0
                    RenderOutput.NORMALS -> 1
                    RenderOutput.OBJECT_ID -> 2
                    RenderOutput.DEPTH -> 3
                }
                val result = NativeRenderer.render(session, angle, output, count, settings.preferHDR)
                when {
                    result < 0 -> unavailable()
                    result == 0 -> invalidateFrame()
                    else -> {
                        dirty = false
                        val vulkan = result and 2 != 0
                        if (vulkan) cacheDirty = true
                        rendererState.value = state.value.copy(
                            backend = if (vulkan) Backend.VULKAN else Backend.OPENGL_ES,
                            hdr = result and 4 != 0,
                            unavailable = false,
                        )
                        if (state.value.model != null && !state.value.loading) {
                            frameToken.value = FrameToken(state.value.versionId, viewGeneration, ++frameNumber)
                        }
                    }
                }
            } else {
                previous = 0L
                NativeRenderer.collect(session)
            }
            worker.postDelayed(this, if (attached && active && (dirty || spinning || opening != null || restoring)) 16L else 100L)
        }
    }

    init {
        holder.addCallback(this)
        worker.post { session = NativeRenderer.create(pipelineCache.load()) }
        worker.post(frame)
    }

    private fun saveCache() {
        if (!cacheDirty) return
        NativeRenderer.pipelineCache(session, PipelineCacheFile.LIMIT)?.let {
            if (pipelineCache.save(it)) cacheDirty = false
        }
    }

    override suspend fun open(source: ModelSource) {
        require(source.file.extension.equals("glb", ignoreCase = true))
        openFile(source.file, source.versionId)
    }

    // A local glTF may reference sibling files. It cannot identify a server version.
    internal suspend fun openLocal(file: File) {
        if (file.extension.equals("glb", ignoreCase = true)) {
            open(ModelSource(file, file.nameWithoutExtension))
        } else {
            require(file.extension.equals("gltf", ignoreCase = true))
            openFile(file, null)
        }
    }

    private suspend fun openFile(file: File, version: UUID?) = withContext(dispatcher) {
        if (session == 0L || state.value.unavailable) throw IOException("Renderer unavailable")
        stopOpening()
        val request = Opening(file.absolutePath, version, coroutineContext.job)
        opening = request
        frameToken.value = null
        rendererState.value = state.value.copy(loading = true)
        try {
            request.completion.await()
        } finally {
            // Cancellation of an older coroutine must never cancel its replacement.
            if (opening === request) stopOpening()
        }
    }

    override suspend fun cancelOpen() = withContext(dispatcher) { stopOpening() }

    private fun clearModel() {
        stopOpening()
        restoring = false
        invalidateFrame()
        NativeRenderer.closeModel(session)
        rendererState.value = state.value.copy(loading = false, model = null, versionId = null)
    }

    override suspend fun close() = withContext(dispatcher) { clearModel() }

    override suspend fun pick(request: PickRequest) =
        PickResult.NoHit(request, PickResult.Reason.UNSUPPORTED)

    override suspend fun replacePins(versionId: UUID, pins: List<OverlayPin>) {
        if (pins.isNotEmpty()) throw UnsupportedOperationException("Pins are unavailable")
    }

    override suspend fun capturePreviews(versionId: UUID): PreviewPack =
        throw UnsupportedOperationException("Preview capture is unavailable")

    fun trimMemory() {
        if (!released) worker.post { NativeRenderer.trimMemory(session) }
    }

    override fun configure(settings: RenderSettings) {
        worker.post {
            if (this.settings != settings) {
                this.settings = settings
                invalidateFrame()
            }
        }
    }

    fun setPlayback(resumed: Boolean, play: Boolean, instances: Int) {
        worker.post {
            if (active == resumed && spinning == play && count == instances) return@post
            if (active && !resumed) saveCache()
            active = resumed
            spinning = play
            count = instances
            invalidateFrame()
        }
    }

    override fun surfaceCreated(holder: SurfaceHolder) {
        generation++
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        val id = generation
        val surface = holder.surface
        worker.post {
            if (id < currentGeneration) return@post
            currentGeneration = id
            invalidateFrame()
            val ready = NativeRenderer.surface(session, surface, width, height)
            attached = ready && width > 0 && height > 0
            if (!ready) unavailable() else rendererState.value = state.value.copy(unavailable = false)
        }
    }

    // The worker never waits on the UI thread. All queued window operations
    // finish before SurfaceHolder is allowed to invalidate its Surface.
    private fun drain(close: Boolean) {
        val id = ++generation
        val done = CountDownLatch(1)
        worker.post {
            try {
                currentGeneration = id
                attached = false
                invalidateFrame()
                saveCache()
                NativeRenderer.surface(session, null, 0, 0)
                if (close) {
                    worker.removeCallbacks(frame)
                    clearModel()
                    NativeRenderer.destroy(session)
                    rendererState.value = RendererState()
                    session = 0L
                }
            } finally {
                done.countDown()
            }
        }
        var interrupted = false
        while (true) {
            try {
                done.await()
                break
            } catch (_: InterruptedException) {
                interrupted = true
            }
        }
        if (interrupted) Thread.currentThread().interrupt()
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        if (!released) drain(false)
    }

    fun release() {
        if (released) return
        released = true
        holder.removeCallback(this)
        drain(true)
        thread.quitSafely()
    }
}
