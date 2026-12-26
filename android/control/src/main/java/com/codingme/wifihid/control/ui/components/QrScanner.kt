package com.codingme.wifihid.control.ui.components

import com.codingme.wifihid.control.ui.theme.BreezeTheme

import android.Manifest
import android.content.pm.PackageManager
import android.os.SystemClock
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.camera.core.CameraSelector
import androidx.camera.core.ImageAnalysis
import androidx.camera.core.ImageProxy
import androidx.camera.core.Preview
import androidx.camera.lifecycle.ProcessCameraProvider
import androidx.camera.view.PreviewView
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.QrCodeScanner
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.Text
import androidx.compose.material3.rememberModalBottomSheetState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalLifecycleOwner
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.core.content.ContextCompat
import com.codingme.wifihid.control.ui.theme.HbColors
import com.google.zxing.BarcodeFormat
import com.google.zxing.BinaryBitmap
import com.google.zxing.DecodeHintType
import com.google.zxing.MultiFormatReader
import com.google.zxing.NotFoundException
import com.google.zxing.PlanarYUVLuminanceSource
import com.google.zxing.common.HybridBinarizer
import java.util.concurrent.Executors

/**
 * Live QR scanner bottom sheet (CameraX preview + ZXing core). Used to scan a
 * host pairing QR (`wifihid://<ip>:<port>/?psk=<64hex>&bus=...&enc=1`).
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun QrScannerSheet(
    onScanned: (String) -> Unit,
    onDismiss: () -> Unit,
) {
    val context = LocalContext.current
    var permissionGranted by remember {
        mutableStateOf(
            ContextCompat.checkSelfPermission(context, Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED,
        )
    }
    val launcher = rememberLauncherForActivityResult(ActivityResultContracts.RequestPermission()) { granted ->
        permissionGranted = granted
    }
    LaunchedEffect(Unit) {
        if (!permissionGranted) launcher.launch(Manifest.permission.CAMERA)
    }
    val sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true)

    ModalBottomSheet(
        onDismissRequest = onDismiss,
        sheetState = sheetState,
        containerColor = BreezeTheme.colors.surface,
        shape = RoundedCornerShape(topStart = 28.dp, topEnd = 28.dp),
        dragHandle = { androidx.compose.material3.BottomSheetDefaults.DragHandle(color = BreezeTheme.colors.border) },
    ) {
        Column(
            modifier = Modifier.fillMaxWidth().padding(horizontal = 20.dp).padding(bottom = 26.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            Text("扫描主机配对二维码", style = MaterialTheme.typography.titleLarge, color = BreezeTheme.colors.onSurface)
            Spacer(Modifier.height(4.dp))
            Text(
                "将手机桥接 App 或 PC 目标显示的 wifihid:// 配对二维码放入取景框",
                style = MaterialTheme.typography.bodySmall.copy(color = BreezeTheme.colors.onSurfaceVariant, textAlign = TextAlign.Center),
            )
            Spacer(Modifier.height(14.dp))
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .height(320.dp)
                    .clip(RoundedCornerShape(22.dp))
                    .background(BreezeTheme.colors.onSurface),
            ) {
                if (permissionGranted) {
                    QrCameraPreview(
                        modifier = Modifier.fillMaxSize(),
                        onDecoded = { value -> onScanned(value) },
                    )
                    // Simple viewfinder corner frame
                    Box(
                        modifier = Modifier
                            .align(Alignment.Center)
                            .size(210.dp)
                            .clip(RoundedCornerShape(18.dp)),
                    ) {
                        Box(
                            modifier = Modifier
                                .fillMaxSize()
                                .padding(1.dp),
                        )
                    }
                } else {
                    Column(
                        modifier = Modifier.fillMaxSize().padding(20.dp),
                        verticalArrangement = Arrangement.Center,
                        horizontalAlignment = Alignment.CenterHorizontally,
                    ) {
                        Icon(Icons.Rounded.QrCodeScanner, contentDescription = null, tint = BreezeTheme.colors.brand, modifier = Modifier.size(42.dp))
                        Spacer(Modifier.height(10.dp))
                        Text(
                            "需要相机权限才能扫描二维码",
                            style = MaterialTheme.typography.bodyMedium.copy(color = Color.White),
                        )
                        Spacer(Modifier.height(14.dp))
                        PrimaryButton(
                            text = "授权相机",
                            onClick = { launcher.launch(Manifest.permission.CAMERA) },
                            height = 42.dp,
                        )
                    }
                }
            }
            Spacer(Modifier.height(12.dp))
            Text(
                "识别成功后会自动填入配对 URI；也可以关闭扫码改为手动粘贴。",
                style = MaterialTheme.typography.labelSmall.copy(color = BreezeTheme.colors.muted, textAlign = TextAlign.Center),
            )
            Spacer(Modifier.height(14.dp))
            SecondaryButton(text = "改为粘贴 URI", onClick = onDismiss, modifier = Modifier.fillMaxWidth())
        }
    }
}

@Composable
private fun QrCameraPreview(
    modifier: Modifier,
    onDecoded: (String) -> Unit,
) {
    val context = LocalContext.current
    val lifecycleOwner = LocalLifecycleOwner.current
    var decoded by remember { mutableStateOf(false) }
    var provider: ProcessCameraProvider? = null
    val executor = remember { Executors.newSingleThreadExecutor() }

    DisposableEffect(Unit) {
        onDispose {
            runCatching { provider?.unbindAll() }
            executor.shutdown()
        }
    }

    AndroidView(
        modifier = modifier,
        factory = { ctx ->
            val previewView = PreviewView(ctx).apply {
                scaleType = PreviewView.ScaleType.FILL_CENTER
                implementationMode = PreviewView.ImplementationMode.COMPATIBLE
            }
            val mainExecutor = ContextCompat.getMainExecutor(ctx)
            val future = ProcessCameraProvider.getInstance(ctx)
            future.addListener({
                try {
                    val cameraProvider = future.get()
                    provider = cameraProvider
                    val preview = Preview.Builder().build().also {
                        it.setSurfaceProvider(previewView.surfaceProvider)
                    }
                    val analysis = ImageAnalysis.Builder()
                        .setBackpressureStrategy(ImageAnalysis.STRATEGY_KEEP_ONLY_LATEST)
                        .build()
                    analysis.setAnalyzer(executor, QrAnalyzer { value ->
                        if (!decoded) {
                            decoded = true
                            mainExecutor.execute { onDecoded(value) }
                        }
                    })
                    cameraProvider.unbindAll()
                    cameraProvider.bindToLifecycle(
                        lifecycleOwner,
                        CameraSelector.DEFAULT_BACK_CAMERA,
                        preview,
                        analysis,
                    )
                } catch (_: Throwable) {
                    // Camera unavailable (permission revoked / emulator): stay on dark preview.
                }
            }, mainExecutor)
            previewView
        },
    )
}

private class QrAnalyzer(private val onDecoded: (String) -> Unit) : ImageAnalysis.Analyzer {
    private val reader = MultiFormatReader().apply {
        setHints(
            mapOf(
                DecodeHintType.POSSIBLE_FORMATS to listOf(BarcodeFormat.QR_CODE),
                DecodeHintType.TRY_HARDER to true,
                DecodeHintType.CHARACTER_SET to "UTF-8",
            ),
        )
    }
    private var lastAttempt = 0L
    private var done = false

    override fun analyze(image: ImageProxy) {
        try {
            if (done) return
            val now = SystemClock.elapsedRealtime()
            if (now - lastAttempt < 160L) return
            lastAttempt = now
            val plane = image.planes[0]
            val buffer = plane.buffer
            val data = ByteArray(plane.rowStride * image.height)
            val len = minOf(buffer.remaining(), data.size)
            if (len <= 0) return
            buffer.get(data, 0, len)
            val source = PlanarYUVLuminanceSource(
                data,
                plane.rowStride,
                image.height,
                0,
                0,
                image.width,
                image.height,
                false,
            )
            val bitmap = BinaryBitmap(HybridBinarizer(source))
            val result = reader.decodeWithState(bitmap)
            val text = result.text
            if (!text.isNullOrBlank()) {
                done = true
                onDecoded(text)
            }
        } catch (_: NotFoundException) {
            // keep scanning next frame
        } catch (_: Throwable) {
            // ignore malformed frames
        } finally {
            reader.reset()
            image.close()
        }
    }
}
