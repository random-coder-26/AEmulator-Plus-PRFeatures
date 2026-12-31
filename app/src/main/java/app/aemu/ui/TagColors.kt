package app.aemu.ui

import androidx.compose.ui.graphics.Color

/**
 * Card colours of the platform tags that are picked by the tag itself, shared by the list and the 3D library.
 * Looked up by the tag alone: the device brand (a Firefox OS phone by LG or Sony) must not win over it.
 */
internal fun platformTagColors(skin: String): List<Color>? {
    val s = skin.lowercase()
    return when {
        s.startsWith("nokia x") -> listOf(Color(0xFF2979FF), Color(0xFF001A57))      // Nokia X Platform: Nokia blue
        s.startsWith("castos") -> listOf(Color(0xFF00BFA5), Color(0xFF263238))       // CastOS: teal into slate
        s.startsWith("firefox os") -> listOf(Color(0xFFFFB000), Color(0xFFD7300F))   // Firefox OS: flame
        s.startsWith("kaios") -> listOf(Color(0xFF9C4DFF), Color(0xFF3A0F7A))        // KaiOS: violet
        s.startsWith("ubuntu touch") -> listOf(Color(0xFFE95420), Color(0xFF5E2750)) // Ubuntu: orange into aubergine
        s == "zenui" || s == "asus ui" -> listOf(Color(0xFFB0875A), Color(0xFF3E2A1B))  // ASUS: bronze
        s == "liquid ui" || s == "acer ui" -> listOf(Color(0xFF83B81A), Color(0xFF2F4A00)) // Acer: leaf green
        else -> null
    }
}
