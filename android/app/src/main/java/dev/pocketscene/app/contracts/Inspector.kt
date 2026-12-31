package dev.pocketscene.app.contracts

import java.io.File
import java.util.UUID
import kotlin.math.abs
import kotlinx.coroutines.flow.StateFlow

/** Identity of the bytes actually opened. A local GLB has no server version yet. */
data class ModelSource(val file: File, val sha256: String, val versionId: UUID? = null) {
    init {
        require(sha256.matches(Regex("[0-9a-f]{64}")))
    }
}

/** Source glTF indices survive vertex repacking. The wire adapter sends [a, b, c] as barycentric. */
data class SurfaceAnchor(
    val nodeIndex: Int,
    val primitiveIndex: Int,
    val triangleIndex: Int,
    val a: Double,
    val b: Double,
    val c: Double,
) {
    init {
        require(nodeIndex >= 0 && primitiveIndex >= 0 && triangleIndex >= 0)
        require(a in 0.0..1.0 && b in 0.0..1.0 && c in 0.0..1.0)
        require(abs(a + b + c - 1.0) <= 1e-5)
    }
}

data class FrameToken(
    val versionId: UUID?,
    val viewGeneration: Long,
    val frameNumber: Long,
    val instanceCount: Int = 1,
) {
    init {
        require(viewGeneration >= 0 && frameNumber >= 0 && instanceCount > 0)
    }
}

data class PickRequest(val id: UUID, val frame: FrameToken, val u: Float, val v: Float) {
    init {
        require(u in 0f..1f && v in 0f..1f)
    }
}

sealed interface PickResult {
    val request: PickRequest

    data class Hit(override val request: PickRequest, val anchor: SurfaceAnchor) : PickResult
    data class NoHit(override val request: PickRequest, val reason: Reason) : PickResult
    enum class Reason { MISS, CANCELLED, STALE_FRAME, UNSUPPORTED, ERROR }
}

data class VersionAnchor(val versionId: UUID, val anchor: SurfaceAnchor)

/** Only the pending tap on the currently displayed single model may create a shared pin. */
fun PickResult.sharedAnchor(pending: PickRequest?, current: FrameToken?): VersionAnchor? {
    if (current == null || this !is PickResult.Hit || request != pending ||
        request.frame != current || current.instanceCount != 1
    ) {
        return null
    }
    return VersionAnchor(current.versionId ?: return null, anchor)
}

data class OverlayPin(val id: UUID, val location: VersionAnchor)

enum class PreviewView(val part: String) {
    FRONT("front"), BACK("back"), LEFT("left"), RIGHT("right"), ANGLED("angled")
}

/** Caller owns these temporary files until upload finishes or is cancelled. */
class PreviewPack(val versionId: UUID, files: Map<PreviewView, File>) {
    val files = files.toMap()

    init {
        require(this.files.keys == PreviewView.entries.toSet())
    }
}

enum class Backend { VULKAN, OPENGL_ES }
enum class RenderOutput { SHADED, NORMALS, OBJECT_ID, DEPTH }

data class RenderSettings(
    val output: RenderOutput = RenderOutput.SHADED,
    val preferHDR: Boolean = true,
)

/** Statistics of the active scene. Triangles count visible node instances after import. */
data class ModelInfo(
    val meshes: Int,
    val primitives: Int,
    val instances: Int,
    val triangles: Long,
    val materials: Int,
    val textures: Int,
    val textureBytes: Long,
)

data class RendererState(
    val backend: Backend? = null,
    val hdr: Boolean = false,
    val loading: Boolean = false,
    val model: ModelInfo? = null,
    val versionId: UUID? = null,
    val unavailable: Boolean = false,
)

/** A implements this boundary. B supplies cached GLBs and version-filtered annotations. */
interface Inspector {
    val state: StateFlow<RendererState>
    fun configure(settings: RenderSettings)

    /** Null during detach, before first presentation and while the selected output cannot be picked. */
    val currentFrame: StateFlow<FrameToken?>
    /** Returns at activation. The caller retains the file until replacement or close.
     * A failed import throws IOException. Superseded or cancelled opens throw CancellationException.
     */
    suspend fun open(source: ModelSource)
    suspend fun cancelOpen()
    suspend fun pick(request: PickRequest): PickResult
    suspend fun replacePins(versionId: UUID, pins: List<OverlayPin>)
    suspend fun capturePreviews(versionId: UUID): PreviewPack
    suspend fun close()
}
