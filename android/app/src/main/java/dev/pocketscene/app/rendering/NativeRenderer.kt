package dev.pocketscene.app.rendering

import android.view.Surface
internal object NativeRenderer {
    init {
        System.loadLibrary("pocketscene-jni")
    }

    @JvmStatic external fun create(cache: ByteArray?): Long
    @JvmStatic external fun pipelineCache(handle: Long, limit: Int): ByteArray?
    @JvmStatic external fun destroy(handle: Long)
    @JvmStatic external fun surface(handle: Long, surface: Surface?, width: Int, height: Int): Boolean
    @JvmStatic external fun render(handle: Long, angle: Float, output: Int, instances: Int, preferHDR: Boolean): Int
    @JvmStatic external fun collect(handle: Long)
    @JvmStatic external fun openModel(handle: Long, path: String): Boolean
    @JvmStatic external fun cancelImport(handle: Long)
    @JvmStatic external fun closeModel(handle: Long)
    @JvmStatic external fun modelStats(handle: Long): LongArray
    @JvmStatic external fun pollModel(handle: Long): Int
    @JvmStatic external fun trimMemory(handle: Long)

    fun status(): String = nativeStatus()

    @JvmStatic
    private external fun nativeStatus(): String
}
