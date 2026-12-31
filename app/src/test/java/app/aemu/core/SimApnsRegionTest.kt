package app.aemu.core

import java.io.File
import java.nio.file.Files
import org.junit.Assert.assertEquals
import org.junit.Test

/** Added for AEmulator Plus (2026-12-26): the default SIM follows the firmware region, not the first apns-conf entry (202 = Greece, el_GR). */
class SimApnsRegionTest {
    private val apns = """<?xml version="1.0" encoding="utf-8"?><apns version="8">
        <apn carrier="COSMOTE" mcc="202" mnc="01" apn="internet" type="default,supl"/>
        <apn carrier="Vodafone UK" mcc="234" mnc="15" apn="wap.vodafone.co.uk" type="default,supl"/>
        <apn carrier="Partner" mcc="425" mnc="01" apn="internet" type="default,supl"/></apns>"""

    private fun tree(vararg files: Pair<String, String>): File {
        val root = Files.createTempDirectory("simapns").toFile()
        File(root, "system/etc").mkdirs(); File(root, "system/etc/apns-conf.xml").writeText(apns)
        for ((p, c) in files) File(root, p).apply { parentFile.mkdirs() }.writeText(c)
        return root
    }

    @Test fun localeRegionOfBuildPropPicksThatCountry() {
        val r = tree("system/build.prop" to "ro.product.locale.region=GB\n")
        try { assertEquals("234" to "15", SimApns.automaticOperator(r)) } finally { r.deleteRecursively() }
    }

    @Test fun cscCountryBeatsBuildProp() {
        val r = tree("system/build.prop" to "ro.product.locale.region=GB\n",
            "system/csc/customer.xml" to "<CustomerData><GeneralInfo><CountryISO>IL</CountryISO></GeneralInfo></CustomerData>")
        try { assertEquals("425" to "01", SimApns.automaticOperator(r)) } finally { r.deleteRecursively() }
    }

    @Test fun noRegionGivesTheNeutralNetworkNotTheFirstEntry() {
        val r = tree("system/build.prop" to "ro.product.manufacturer=samsung\n")
        try { assertEquals("310" to "260", SimApns.automaticOperator(r)) } finally { r.deleteRecursively() }
    }
}
