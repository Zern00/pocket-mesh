package dev.pocketscene.app.rendering

import androidx.test.core.app.ActivityScenario
import androidx.test.platform.app.InstrumentationRegistry
import dev.pocketscene.app.MainActivity
import dev.pocketscene.app.contracts.Inspector
import dev.pocketscene.app.contracts.ModelSource
import dev.pocketscene.app.contracts.RenderOutput
import dev.pocketscene.app.contracts.RenderSettings
import java.io.File
import java.io.IOException
import java.security.MessageDigest
import java.util.UUID
import kotlinx.coroutines.async
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withTimeout
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class InspectorTest {
    @Test
    fun openConfigureReplaceCancelAndClose() {
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val root = File(instrumentation.targetContext.cacheDir, UUID.randomUUID().toString())
        root.mkdir()
        fun source(bytes: ByteArray): ModelSource {
            val digest = MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }
            val file = File(root, "$digest.glb").apply { writeBytes(bytes) }
            return ModelSource(file, digest, UUID.randomUUID())
        }
        try {
            // Shared triangle from tools/contract_samples.py.
            val first = source(instrumentation.context.assets.open("triangle.glb").use { it.readBytes() })
            val next = first.copy(versionId = UUID.randomUUID())
            val invalid = source(byteArrayOf(1, 2, 3))
            ActivityScenario.launch(MainActivity::class.java).use { scenario ->
                lateinit var view: NativeRendererView
                scenario.onActivity {
                    view = NativeRendererView(it)
                    it.setContentView(view)
                    view.setPlayback(true, false, 1)
                }
                try {
                    val inspector: Inspector = view
                    runBlocking {
                        withTimeout(45_000) {
                            inspector.configure(RenderSettings(RenderOutput.NORMALS, preferHDR = false))
                            inspector.open(first)
                            val frame = inspector.currentFrame.first { it != null }!!
                            assertEquals(first.versionId, frame.versionId)
                            assertFalse(inspector.state.value.hdr)
                            assertEquals(1L, inspector.state.value.model!!.triangles)

                            inspector.open(next)
                            val replacement = inspector.currentFrame.first { it?.versionId == next.versionId }!!
                            assertTrue(replacement.viewGeneration > frame.viewGeneration)
                            try {
                                inspector.open(invalid)
                                error("Invalid file was accepted")
                            } catch (_: IOException) {
                                assertEquals(next.versionId, inspector.state.value.versionId)
                                assertEquals(1L, inspector.state.value.model!!.triangles)
                            }
                            view.setPlayback(false, false, 1)
                            val pending = async { inspector.open(first) }
                            inspector.state.first { it.loading }
                            inspector.cancelOpen()
                            pending.join()
                            assertTrue(pending.isCancelled)
                            assertFalse(inspector.state.value.loading)
                            assertEquals(next.versionId, inspector.state.value.versionId)
                            inspector.close()
                            inspector.close()
                            assertNull(inspector.state.value.model)
                            assertNull(inspector.currentFrame.value)
                        }
                    }
                } finally {
                    scenario.onActivity { view.release() }
                }
            }
        } finally {
            root.deleteRecursively()
        }
    }
}
