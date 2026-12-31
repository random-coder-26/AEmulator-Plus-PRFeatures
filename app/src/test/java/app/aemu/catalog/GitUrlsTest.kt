package app.aemu.catalog

import org.junit.Assert.*
import org.junit.Test

class GitUrlsTest {
    private val dump = "https://dumps.tadiphone.dev/dumps/realme/re54d1"
    private val branch = "RMX3265_ctcc-user-11-RP1A.201005.001-17120-release-keys"

    @Test fun cgitStyleTreeLinkWithBranchInTheQuery() {
        val s = GitUrls.parse("$dump/tree/?h=$branch")!!
        assertEquals(listOf("$dump.git", dump), s.repoUrls)
        assertEquals(listOf(branch), s.branches)
        assertEquals("re54d1 · $branch", s.label)
    }

    @Test fun itelDumpLinkFromTheClipboard() {
        val repo = "https://dumps.tadiphone.dev/dumps/itel/itel-s686ln"
        val b = "tssi_arm64_itel_full-user-15-AP3A.240905.015.A2-23866-release-keys"
        val s = GitUrls.parse(GitUrls.firstUrl("$repo/tree/?h=$b")!!)!!
        assertEquals(listOf("$repo.git", repo), s.repoUrls)
        assertEquals(listOf(b), s.branches)
    }

    @Test fun gitlabDashTreeLinkWithBranchInThePath() {
        val s = GitUrls.parse("$dump/-/tree/$branch")!!
        assertEquals(listOf("$dump.git", dump), s.repoUrls)
        assertEquals(listOf(branch), s.branches)
    }

    @Test fun branchWithSlashesAndAPathInsideTheRepositoryOffersEveryPrefix() {
        val s = GitUrls.parse("https://github.com/owner/repo/tree/release/1.0/app/src")!!
        assertEquals(listOf("release/1.0/app/src", "release/1.0/app", "release/1.0", "release"), s.branches)
        assertEquals(listOf("https://github.com/owner/repo.git", "https://github.com/owner/repo"), s.repoUrls)
    }

    @Test fun dotGitAddressIsTheRepositoryItself() {
        val s = GitUrls.parse("$dump.git")!!
        assertEquals(listOf("$dump.git"), s.repoUrls)
        assertTrue(s.branches.isEmpty())
        assertEquals("re54d1", s.label)
    }

    @Test fun dotGitAddressWithATrailingSlashAndAView() {
        assertEquals(listOf("https://example.org/a/b.git"), GitUrls.parse("https://example.org/a/b.git/")!!.repoUrls)
        val s = GitUrls.parse("https://example.org/a/b.git/tree/dev")!!
        assertEquals(listOf("https://example.org/a/b.git"), s.repoUrls)
        assertEquals(listOf("dev"), s.branches)
    }

    @Test fun giteaBranchView() {
        val s = GitUrls.parse("https://codeberg.org/owner/repo/src/branch/feature/x")!!
        assertEquals(listOf("feature/x", "feature"), s.branches)
        assertEquals("https://codeberg.org/owner/repo.git", s.repoUrls.first())
    }

    @Test fun barePageOfAKnownForgeIsARepository() {
        assertEquals(listOf("https://github.com/owner/repo.git", "https://github.com/owner/repo"),
            GitUrls.parse("https://github.com/owner/repo")!!.repoUrls)
        assertNotNull(GitUrls.parse("https://github.com/mrdoob/three.js"))
        assertNotNull(GitUrls.parse("https://gitlab.com/group/sub/project"))
        assertNotNull(GitUrls.parse("https://dumps.tadiphone.dev/dumps/xiaomi/vayu"))
    }

    @Test fun otherLinksAreNotRepositories() {
        // a download, a page of a forge that is not a repository, an unknown site, a bare host, a non-web scheme
        assertNull(GitUrls.parse("https://example.org/firmware/rom.zip"))
        assertNull(GitUrls.parse("https://github.com/owner/repo/releases/download/v1/rom.zip"))
        assertNull(GitUrls.parse("https://github.com/owner/repo/blob/main/README.md"))
        assertNull(GitUrls.parse("https://github.com/topics/android"))
        assertNull(GitUrls.parse("https://github.com/owner"))
        assertNull(GitUrls.parse("https://github.com/"))
        assertNull(GitUrls.parse("https://dumps.tadiphone.dev/dumps/realme/re54d1/-/blob/main/README.md"))
        assertNull(GitUrls.parse("https://www.mediafire.com/file/abc/rom.zip/file"))
        assertNull(GitUrls.parse("git@github.com:owner/repo.git"))
        assertNull(GitUrls.parse("ftp://example.org/a/b.git"))
        assertNull(GitUrls.parse("https://user:pass@example.org/a/b.git"))
    }

    @Test fun firstUrlOfTheClipboardText() {
        assertEquals("https://github.com/owner/repo.git", GitUrls.firstUrl("git clone https://github.com/owner/repo.git"))
        assertEquals("https://example.org/rom.zip", GitUrls.firstUrl("  see (https://example.org/rom.zip), thanks\nand https://other.org/x"))
        assertEquals("https://example.org/a?b=1", GitUrls.firstUrl("<https://example.org/a?b=1>."))
        assertNull(GitUrls.firstUrl("no link here"))
        assertNull(GitUrls.firstUrl(""))
        assertNull(GitUrls.firstUrl(null))
    }
}
