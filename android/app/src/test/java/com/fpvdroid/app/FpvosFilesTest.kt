package com.fpvdroid.app

import org.junit.Assert.assertArrayEquals
import org.junit.Assume.assumeTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

/** The unpacking of the files an APK is built with. Skipped where it is built with none. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class FpvosFilesTest {
    @Test
    fun whatTheApkCarriesIsUnpackedWholeAndAgainWhenOneIsGone() {
        val app = RuntimeEnvironment.getApplication()
        val names = app.assets.list("fpvos").orEmpty()
        assumeTrue(names.isNotEmpty())
        val dir = FpvosFiles.dir(app)
        fun check() = names.forEach { name ->
            assertArrayEquals(name, app.assets.open("fpvos/$name").use { it.readBytes() }, dir.resolve(name).readBytes())
        }
        check()
        dir.resolve(names.first()).delete()
        FpvosFiles.dir(app)
        check()
    }
}
