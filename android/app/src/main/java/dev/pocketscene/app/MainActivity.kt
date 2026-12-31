package dev.pocketscene.app

import android.os.Bundle
import android.util.Log
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.ui.platform.LocalContext
import dev.pocketscene.app.contracts.Backend
import dev.pocketscene.app.contracts.RenderOutput
import dev.pocketscene.app.contracts.RenderSettings
import dev.pocketscene.app.rendering.stageModel
import java.io.File
import java.io.IOException
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.launch
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalWindowInfo
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import dev.pocketscene.app.rendering.NativeRenderer
import dev.pocketscene.app.rendering.NativeRendererView
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

private val ink = Color(0xFF101723)
private val panel = Color(0xFF1F2B3D)
private val muted = Color(0xFFA8BACF)
private val accent = Color(0xFF81D6FF)

class MainActivity : ComponentActivity() {
    private var active by mutableStateOf(false)

    private var renderer: NativeRendererView? = null

    override fun onTrimMemory(level: Int) {
        super.onTrimMemory(level)
        renderer?.trimMemory()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContent {
            MaterialTheme(colorScheme = darkColorScheme(primary = accent, surface = ink)) {
                PocketSceneApp(active) { renderer = it }
            }
        }
    }

    override fun onResume() {
        super.onResume()
        active = true
    }

    override fun onPause() {
        active = false
        super.onPause()
    }
}

@Composable
private fun PocketSceneApp(active: Boolean, setRenderer: (NativeRendererView?) -> Unit) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var path by rememberSaveable { mutableStateOf<String?>(null) }
    var view by remember { mutableStateOf<NativeRendererView?>(null) }
    var modelName by rememberSaveable { mutableStateOf<String?>(null) }
    val renderer = view?.state?.collectAsState()?.value
    var loading by remember { mutableStateOf(false) }
    var failed by remember { mutableStateOf(false) }
    LaunchedEffect(view) {
        val target = view ?: return@LaunchedEffect
        val saved = path ?: return@LaunchedEffect
        try {
            target.openLocal(File(saved))
        } catch (e: IOException) {
            path = null
            modelName = null
            failed = true
        }
    }
    var playing by rememberSaveable { mutableStateOf(false) }
    var many by rememberSaveable { mutableStateOf(false) }
    val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenMultipleDocuments()) { files ->
        if (files.isNotEmpty()) scope.launch {
            val target = view ?: return@launch
            loading = true
            failed = false
            try {
                val model = withContext(Dispatchers.IO) { stageModel(context, files) }
                target.openLocal(File(model.path))
                modelName = model.name
                path = model.path
                playing = false
                many = false
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                Log.e("PocketScene", "Cannot open the selected model", e)
                failed = true
            } finally {
                loading = false
            }
        }
    }
    val busy = loading || renderer?.loading == true
    var output by rememberSaveable { mutableIntStateOf(0) }
    val status = when {
        renderer?.unavailable == true -> "Renderer unavailable"
        renderer?.backend == null -> "Starting GPU…"
        else -> (if (renderer.backend == Backend.VULKAN) "Vulkan" else "OpenGL ES") +
            (if (renderer.hdr) "  /  HDR" else "  /  LDR")
    }
    var diagnostics by remember { mutableStateOf(false) }
    val compact = LocalWindowInfo.current.containerSize.height < with(LocalDensity.current) { 500.dp.roundToPx() }
    Column(
        Modifier.fillMaxSize().background(ink).safeDrawingPadding(),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Row(
            Modifier.fillMaxWidth().padding(horizontal = 20.dp).height(if (compact) 48.dp else 72.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Canvas(Modifier.size(26.dp)) {
                val s = size.width
                val vertices = listOf(.5f to .02f, .92f to .25f, .92f to .74f, .5f to .98f, .08f to .74f, .08f to .25f)
                    .map { Offset(it.first * s, it.second * s) }
                fun edge(a: Offset, b: Offset) = drawLine(accent, a, b, 1.8.dp.toPx(), StrokeCap.Round)
                vertices.indices.forEach { edge(vertices[it], vertices[(it + 1) % 6]) }
                listOf(1, 3, 5).forEach { edge(vertices[it], center) }
            }
            Spacer(Modifier.width(10.dp))
            Text("PocketScene", fontWeight = FontWeight.SemiBold, color = Color.White, fontSize = 20.sp)
            Spacer(Modifier.weight(1f))
            TextButton(onClick = { diagnostics = true }) {
                Text(status, color = accent, fontSize = 13.sp)
            }
        }
        AndroidView(
            factory = { ctx ->
                NativeRendererView(ctx).also {
                    view = it
                    setRenderer(it)
                }
            },
            modifier = Modifier.fillMaxWidth().weight(1f),
            onRelease = { view = null; setRenderer(null); it.release() },
            update = {
                it.configure(RenderSettings(output = RenderOutput.entries[output]))
                it.setPlayback(active && !diagnostics, playing, if (many) 1000 else 1)
            },
        )
        Column(
            Modifier.widthIn(max = 620.dp).fillMaxWidth()
                .padding(horizontal = 20.dp, vertical = if (compact) 6.dp else 20.dp),
            verticalArrangement = Arrangement.spacedBy(if (compact) 6.dp else 16.dp),
        ) {
            Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.fillMaxWidth()) {
                Column(Modifier.weight(1f)) {
                    Text(modelName ?: "Trefoil", maxLines = 1, fontWeight = FontWeight.SemiBold,
                        color = Color.White, fontSize = 17.sp)
                    if (!compact) Text(if (failed) "Import failed" else "Mesh preview", color = muted, fontSize = 13.sp)
                }
                if (modelName == null) {
                    TextButton(onClick = { many = !many }) {
                        Text(if (many) "1,000" else "1×", color = accent)
                    }
                    TextButton(onClick = { playing = !playing }, modifier = Modifier.background(panel, CircleShape)) {
                        Text(if (playing) "Pause" else "Play", color = Color.White)
                    }
                }
                TextButton(enabled = !busy, onClick = { picker.launch(arrayOf("*/*")) }) {
                    Text(if (busy) "Loading…" else "Open", color = accent)
                }
            }
            Row(Modifier.fillMaxWidth().background(panel, RoundedCornerShape(16.dp)).padding(4.dp)) {
                listOf("Shaded", "Normals", "IDs", "Depth").forEachIndexed { i, label ->
                    val selected = output == i
                    Box(
                        Modifier.weight(1f).height(44.dp).clip(RoundedCornerShape(12.dp))
                            .background(if (selected) accent else Color.Transparent)
                            .clickable { output = i },
                        contentAlignment = Alignment.Center,
                    ) {
                        Text(label, color = if (selected) ink else muted, fontSize = 14.sp, fontWeight = FontWeight.Medium)
                    }
                }
            }
        }
    }
    if (diagnostics) {
        val report by produceState("Checking both backends…") {
            value = withContext(Dispatchers.IO) { NativeRenderer.status() }
        }
        AlertDialog(
            onDismissRequest = { diagnostics = false },
            title = { Text("GPU diagnostics") },
            text = { Text(report) },
            confirmButton = { TextButton(onClick = { diagnostics = false }) { Text("Close") } },
        )
    }
}
