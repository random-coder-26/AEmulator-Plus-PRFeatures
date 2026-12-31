/* AEmulator Plus addition, 2026-12-28: "Import from clipboard" - which links are git repositories. GPL-3.0; see NOTICE.md. */
package app.aemu.catalog

import java.net.URI
import java.net.URLDecoder

/**
 * A git repository to take firmware from.
 *
 * [repoUrls] are the addresses to try, in order (the ".git" form first, which is the clone address of cgit and works on the
 * big forges too; then the address as it is, for hosts that do not use ".git"). [branches] are the branch or tag names the link points at, most likely first; empty means the
 * repository's default branch. [label] is what the progress shows.
 */
data class GitSource(val repoUrls: List<String>, val branches: List<String>, val label: String)

/**
 * Tells a git repository from a download link. Only addresses that are certainly a repository count, because a
 * link that is not one goes through [RomDownloader] (and then, if it is a page, to the browser):
 *  - a path with a ".git" part (`https://host/dumps/realme/re54d1.git`);
 *  - a web view of a branch: `.../tree/<branch>`, GitLab's `.../-/tree/<branch>`, cgit's `.../tree/?h=<branch>`
 *    (what device dump sites such as dumps.tadiphone.dev link to), Gitea's `.../src/branch/<branch>`;
 *  - the bare repository page of a well known forge (`https://github.com/owner/repo`).
 */
object GitUrls {
    private val LINK = Regex("""https?://[^\s<>"'`]+""", RegexOption.IGNORE_CASE)

    /** Characters a link at the end of a sentence or inside brackets does not own. */
    private const val TRAILING = ".,;:!?)]}>'\""

    /** The first http(s) link in [text] (what the clipboard held), without punctuation that follows it; null when there is none. */
    fun firstUrl(text: String?): String? {
        if (text.isNullOrBlank()) return null
        val m = LINK.find(text) ?: return null
        return CatalogUrls.valid(m.value.trimEnd { it in TRAILING })
    }

    /** Forges whose `host/<owner>/<repo>` page is a repository. Value: the number of path segments of a repository, or null for "two or more" (GitLab groups). */
    private val FORGES: Map<String, Int?> = mapOf(
        "github.com" to 2, "codeberg.org" to 2, "bitbucket.org" to 2, "git.sr.ht" to 2, "gitea.com" to 2,
        "gitlab.com" to null, "dumps.tadiphone.dev" to null,
    )

    /** First path segments of a forge that are site pages, never an owner. */
    private val SITE_PAGES = setOf("orgs", "topics", "settings", "sponsors", "marketplace", "features", "about", "pricing",
        "explore", "collections", "users", "enterprise", "login", "signup", "search", "notifications", "-", "api", "help")

    /** Path parts of a forge that show something other than the repository: such a link is not taken for the repository. */
    private val OTHER_VIEWS = setOf("blob", "raw", "blame", "commit", "commits", "issues", "merge_requests", "pulls", "pull",
        "releases", "archive", "wiki", "tags", "branches", "pipelines", "actions", "compare", "-")

    fun parse(raw: String): GitSource? {
        val url = CatalogUrls.valid(raw) ?: return null
        val uri = runCatching { URI(url) }.getOrNull() ?: return null
        val host = uri.host?.lowercase() ?: return null
        val authority = "${uri.scheme.lowercase()}://${uri.rawAuthority}"
        val segs = uri.path.orEmpty().split('/').filter { it.isNotEmpty() }
        if (segs.isEmpty()) return null
        val query = query(uri.rawQuery)

        // 1. a ".git" part: the repository ends there, what follows may be a view of it (".git/tree/<branch>")
        val gitAt = segs.indexOfFirst { it.length > 4 && it.endsWith(".git", true) }
        if (gitAt >= 0) {
            val after = segs.drop(gitAt + 1).let { if (it.firstOrNull() == "-") it.drop(1) else it }
            val parts = if (after.firstOrNull() == "tree") after.drop(1) else emptyList()
            return source(authority, segs.subList(0, gitAt + 1), branches(parts, query))
        }

        // 2. a view of a branch
        val treeAt = segs.indexOf("tree")
        if (treeAt >= 2) {
            val repo = segs.subList(0, treeAt).let { if (it.last() == "-") it.dropLast(1) else it }
            if (repo.size >= 2) return source(authority, repo, branches(segs.drop(treeAt + 1), query))
        }
        val srcAt = segs.indexOf("src")
        if (srcAt >= 2 && segs.getOrNull(srcAt + 1).let { it == "branch" || it == "tag" } && segs.size > srcAt + 2)
            return source(authority, segs.subList(0, srcAt), branches(segs.drop(srcAt + 3), query, segs[srcAt + 2]))

        // 3. the page of a repository on a known forge: owner/repo and nothing else
        if (host !in FORGES) return null
        if (segs.first().lowercase() in SITE_PAGES || segs.any { it in OTHER_VIEWS }) return null
        val count = FORGES[host]
        if (if (count == null) segs.size < 2 else segs.size != count) return null
        return source(authority, segs, emptyList())
    }

    /**
     * The branches a view address names. [rest] is what follows the branch's first part: a branch name may contain slashes and
     * be followed by a path inside the repository, so every leading part is a candidate, the longest first. cgit puts the
     * branch in the query (`?h=`), which is exact.
     */
    private fun branches(rest: List<String>, query: Map<String, String>, first: String? = null): List<String> {
        query["h"]?.takeIf { it.isNotBlank() }?.let { return listOf(it) }
        val parts = if (first != null) listOf(first) + rest else rest
        return (parts.size downTo 1).map { parts.subList(0, it).joinToString("/") }
    }

    private fun source(authority: String, repo: List<String>, branches: List<String>): GitSource {
        val path = repo.joinToString("/")
        val plain = "$authority/$path"
        // the ".git" address first: on a cgit host (dumps.tadiphone.dev) the plain address is the web page, and what cgit answers there
        // for "info/refs" is the "dumb" HTTP protocol (every object a request of its own), while ".git" reaches the smart git server
        val urls = if (path.endsWith(".git", true)) listOf(plain) else listOf("$plain.git", plain)
        val name = repo.last().removeSuffix(".git")
        return GitSource(urls, branches, if (branches.isEmpty()) name else "$name · ${branches.first()}")
    }

    private fun query(raw: String?): Map<String, String> {
        if (raw.isNullOrEmpty()) return emptyMap()
        val out = LinkedHashMap<String, String>()
        for (pair in raw.split('&')) {
            val k = pair.substringBefore('=')
            if (k.isEmpty()) continue
            val v = pair.substringAfter('=', "")
            out.putIfAbsent(k, runCatching { URLDecoder.decode(v, "UTF-8") }.getOrDefault(v))
        }
        return out
    }
}
