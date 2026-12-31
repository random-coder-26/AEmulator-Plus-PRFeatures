/* Added for AEmulator Plus, 2026-12-25: the phone's model, chip and GPU names for the performance overlay. GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.core

import android.opengl.EGL14
import android.opengl.EGLConfig
import android.opengl.GLES20
import android.os.Build

data class HostName(val model: String?, val cpu: String?, val gpu: String?)

object HostNames {
    /** a row of the SoC spoofer's database ([SocProfiles.presets]) */
    class Chip(val label: String, val model: String, val platform: String)

    /**
     * What the database calls the phone's chip, or null. [models] are the model codes the phone reports. A platform codename
     * ([platform]) is only trusted when there is no model code, and when every row with it has the same name: several chips
     * share one, so a newer chip would be named as its sibling.
     */
    fun known(models: List<String>, platform: String?, chips: List<Chip>): String? {
        for (m in models) {
            chips.firstOrNull { it.model.equals(m, ignoreCase = true) }?.let { return it.label }
            // the database has suffixes the phone may leave out ("SM7550-AB")
            chips.filter { it.model.substringBefore('-').equals(m, ignoreCase = true) }.map { it.label }.distinct()
                .singleOrNull()?.let { return it }
        }
        if (models.isNotEmpty() || platform == null) return null
        return chips.filter { it.platform.equals(platform, ignoreCase = true) }.map { it.label }.distinct().singleOrNull()
    }

    /** where makers keep the name the phone is sold under; Build.MODEL is often a code */
    private val MARKET_NAMES = listOf(
        "ro.vendor.oplus.market.name", "ro.oplus.market.name", "ro.product.marketname", "ro.product.vendor.marketname",
        "ro.config.marketing_name", "ro.vivo.market.name")

    fun model(manufacturer: String, model: String, prop: (String) -> String?): String? =
        MARKET_NAMES.firstNotNullOfOrNull { prop(it)?.takeIf(String::isNotBlank) }
            ?: model.takeIf { it.isNotBlank() }?.let { if (it.startsWith(manufacturer, ignoreCase = true)) it else "$manufacturer $it".trim() }

    /**
     * "Qualcomm SM8845". [socManufacturer] and [socModel] are Build's (Android 12+, null before); older phones are read
     * from properties.
     */
    fun cpu(socManufacturer: String?, socModel: String?, gpu: String?, chips: List<Chip>, prop: (String) -> String?): String? {
        fun known(v: String?) = v?.trim()?.takeIf { it.isNotEmpty() && !it.equals("unknown", ignoreCase = true) }
        val codes = listOfNotNull(known(socModel), known(prop("ro.soc.model")), known(prop("ro.hardware.chipname")))
        known(codes, known(prop("ro.board.platform")), chips)?.let { return it }
        val model = known(socModel)
            ?: listOf("ro.soc.model", "ro.board.platform", "ro.hardware.chipname").firstNotNullOfOrNull { known(prop(it)) }
            ?: return null
        val low = model.lowercase()
        val maker = known(socManufacturer) ?: known(prop("ro.soc.manufacturer")) ?: when {
            low.startsWith("sm") && low.getOrNull(2)?.isDigit() == true -> "Qualcomm"
            low.startsWith("sdm") || low.startsWith("msm") || gpu?.contains("Adreno") == true -> "Qualcomm"
            low.startsWith("mt") -> "MediaTek"
            low.startsWith("exynos") || low.startsWith("universal") -> "Samsung"
            else -> null
        }
        val name = when {
            maker == null -> null
            maker.equals("QTI", ignoreCase = true) || maker.startsWith("Qualcomm", ignoreCase = true) -> "Qualcomm"
            maker.equals("Mediatek", ignoreCase = true) -> "MediaTek"
            else -> maker
        }
        return listOfNotNull(name, model).joinToString(" ")
    }

    /** The phone's own GL_RENDERER, asked through a throwaway context (the guest's spoofed GPU does not show here). */
    private fun renderer(): String? = runCatching {
        val display = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY)
        val version = IntArray(2)
        if (!EGL14.eglInitialize(display, version, 0, version, 1)) return null
        val configs = arrayOfNulls<EGLConfig>(1)
        val count = IntArray(1)
        EGL14.eglChooseConfig(display, intArrayOf(EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT,
            EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT, EGL14.EGL_NONE), 0, configs, 0, 1, count, 0)
        val config = configs[0] ?: return null
        val context = EGL14.eglCreateContext(display, config, EGL14.EGL_NO_CONTEXT,
            intArrayOf(EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE), 0)
        val surface = EGL14.eglCreatePbufferSurface(display, config, intArrayOf(EGL14.EGL_WIDTH, 1, EGL14.EGL_HEIGHT, 1, EGL14.EGL_NONE), 0)
        try {
            if (EGL14.eglMakeCurrent(display, surface, surface, context)) GLES20.glGetString(GLES20.GL_RENDERER) else null
        } finally {
            // no eglTerminate: the display is shared with the renderer of the guest
            EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT)
            EGL14.eglDestroySurface(display, surface)
            EGL14.eglDestroyContext(display, context)
        }
    }.getOrNull()

    /** Read once per process; call off the main thread. */
    val current: HostName by lazy {
        val gpu = renderer()
        val modern = Build.VERSION.SDK_INT >= 31
        HostName(model(Build.MANUFACTURER, Build.MODEL, SocHost::prop),
            cpu(if (modern) Build.SOC_MANUFACTURER else null, if (modern) Build.SOC_MODEL else null, gpu,
                SocProfiles.presets.map { Chip(it.label, it.model, it.platform) }, SocHost::prop), gpu)
    }
}
