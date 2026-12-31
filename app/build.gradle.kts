import java.util.Properties
import java.security.MessageDigest
import com.android.build.api.instrumentation.AsmClassVisitorFactory
import com.android.build.api.instrumentation.ClassContext
import com.android.build.api.instrumentation.ClassData
import com.android.build.api.instrumentation.FramesComputationMode
import com.android.build.api.instrumentation.InstrumentationParameters
import com.android.build.api.instrumentation.InstrumentationScope
import org.objectweb.asm.ClassVisitor
import org.objectweb.asm.Label
import org.objectweb.asm.MethodVisitor
import org.objectweb.asm.Opcodes

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
    id("org.jetbrains.kotlin.plugin.compose")
}

// Sunset modification, 2026-10-02: ship the actual license and dated notices.
val legalAssetsDir = layout.buildDirectory.dir("generated/legalAssets")
val copyLegalNotices = tasks.register<Copy>("copyLegalNotices") {
    from(rootProject.file("LICENSE"), rootProject.file("NOTICE.md"),
        rootProject.file("docs/build-source.md"), rootProject.file("docs/license-audit.md"))
    into(legalAssetsDir.map { it.dir("legal") })
}

// подпись релиза: keystore.properties в корне (в git не попадает, см. .gitignore);
// без него релиз собирается неподписанным
val signProps = Properties().apply {
    rootProject.file("keystore.properties").takeIf { it.isFile }?.inputStream()?.use { load(it) }
}
val canSign = signProps.getProperty("storeFile")?.let { rootProject.file(it).isFile } == true

// Engine guest files: every kernel carries its own copy of most of them (473 MB, 110 MB of it different, all stored
// uncompressed because of their names). The APK gets each content once, compressed, as assets/blobs/<sha1>, plus
// assets/engines.idx ("path<TAB>sha1<TAB>size"); the app reads them through core/EngineAssets.kt
val engineSrc = file("src/main/assets/engines")
val engineOut = layout.buildDirectory.dir("generated/engineAssets")
val packEngines = tasks.register("packEngines") {
    inputs.dir(engineSrc)
    outputs.dir(engineOut)
    doLast {
        val o = engineOut.get().asFile
        o.deleteRecursively()
        File(o, "blobs").mkdirs()
        val idx = StringBuilder()
        // dot files (.gitkeep in the still empty engines/*-x86 directories) are placeholders, not engine files
        engineSrc.walkTopDown().filter { it.isFile && !it.name.startsWith(".") }.sortedBy { it.invariantSeparatorsPath }.forEach { f ->
            val sha = MessageDigest.getInstance("SHA-1").digest(f.readBytes()).joinToString("") { "%02x".format(it) }
            val b = File(o, "blobs/$sha")
            if (!b.exists()) f.copyTo(b)
            val rel = f.relativeTo(engineSrc).path.replace('\\', '/')
            idx.append("engines/$rel\t$sha\t${f.length()}\n")
        }
        File(o, "engines.idx").writeText(idx.toString())
    }
}
tasks.named("preBuild") { dependsOn(packEngines) }

// Everything in src/main/assets except engines/ (packEngines handles that). The sourceSets block below replaces the
// default assets directory, so without this copy attest/*.der (certificate swap), attest/libaemu_attest.*.so and
// gps/world.bin never reached the APK: assets.open("attest/ec_inter.orig.der") threw and the VM log said
// "attest: certificates not changed: attest/ec_inter.orig.der".
val staticAssetsOut = layout.buildDirectory.dir("generated/staticAssets")
val copyStaticAssets = tasks.register<Sync>("copyStaticAssets") {
    from(file("src/main/assets")) { exclude("engines/**") }
    into(staticAssetsOut)
}
tasks.named("preBuild") { dependsOn(copyStaticAssets) }

// java.util.zip.ZipEntry got its FileTime methods in API 26, and commons-compress calls them while reading a zip:
// NoSuchMethodError on Android 7.1 and older. Every such call inside the library is wrapped in an SDK_INT check;
// below 26 a getter returns null (no such time) and a setter does nothing.
abstract class ZipTimeGuardFactory : AsmClassVisitorFactory<InstrumentationParameters.None> {
    override fun isInstrumentable(classData: ClassData) =
        classData.className.startsWith("org.apache.commons.compress.archivers.")

    override fun createClassVisitor(classContext: ClassContext, nextClassVisitor: ClassVisitor): ClassVisitor =
        object : ClassVisitor(Opcodes.ASM9, nextClassVisitor) {
            override fun visitMethod(
                access: Int, name: String, descriptor: String, signature: String?, exceptions: Array<out String>?,
            ): MethodVisitor = object : MethodVisitor(
                Opcodes.ASM9, super.visitMethod(access, name, descriptor, signature, exceptions),
            ) {
                override fun visitMethodInsn(opcode: Int, owner: String, name: String, desc: String, itf: Boolean) {
                    val zipEntry = owner == "java/util/zip/ZipEntry" ||
                        owner == "org/apache/commons/compress/archivers/zip/ZipArchiveEntry" ||
                        owner == "org/apache/commons/compress/archivers/jar/JarArchiveEntry"
                    val time = "Ljava/nio/file/attribute/FileTime;"
                    val getter = desc == "()$time" &&
                        name in setOf("getLastModifiedTime", "getLastAccessTime", "getCreationTime")
                    val setter = desc.startsWith("($time)") &&
                        name in setOf("setLastModifiedTime", "setLastAccessTime", "setCreationTime")
                    if (!zipEntry || !(getter || setter)) {
                        super.visitMethodInsn(opcode, owner, name, desc, itf)
                        return
                    }
                    val old = Label()
                    val end = Label()
                    super.visitFieldInsn(Opcodes.GETSTATIC, "android/os/Build\$VERSION", "SDK_INT", "I")
                    super.visitIntInsn(Opcodes.BIPUSH, 26)
                    super.visitJumpInsn(Opcodes.IF_ICMPLT, old)
                    super.visitMethodInsn(opcode, owner, name, desc, itf)
                    super.visitJumpInsn(Opcodes.GOTO, end)
                    super.visitLabel(old)
                    super.visitInsn(Opcodes.POP)   // getter: the entry; setter: the time, the entry stays as the result
                    if (getter) super.visitInsn(Opcodes.ACONST_NULL)
                    super.visitLabel(end)
                }
            }
        }
}

androidComponents {
    onVariants { variant ->
        variant.instrumentation.transformClassesWith(ZipTimeGuardFactory::class.java, InstrumentationScope.ALL) {}
        variant.instrumentation.setAsmFramesComputationMode(
            FramesComputationMode.COMPUTE_FRAMES_FOR_INSTRUMENTED_METHODS,
        )
    }
}

android {
    namespace = "app.aemu"
    compileSdk = 36

    defaultConfig {
        applicationId = "app.aemu.plus" // Modified for AEmulator Plus, 2026-10-04: single variant, no clone
        minSdk = 21   // Android 5.0; what hosts before 8.0 do differently is in core/Compat.kt
        // 28: гостевые бинарники запускаются из каталога данных приложения (W^X для targetSdk>=29)
        //noinspection ExpiredTargetSdkVersion
        targetSdk = 28
        versionCode = 325
        versionName = "0.0.0.3.25" // <AEmulator base>.<Plus release>
        // armeabi-v7a (added 2026-12-30): 32-bit ARM phones. The ARMv7-A engines (native/guest32, the 32-bit QEMU translator, binderd, dhdrun)
        // are in jniLibs/armeabi-v7a; what that directory does not have yet (GPU bridge, SELinux daemon, VPN hub, archive library) the app
        // finds out by the file being absent (core/HostAbi.kt) and falls back to software paths.
        ndk { abiFilters += listOf("arm64-v8a", "armeabi-v7a") }
    }

    signingConfigs {
        if (canSign) create("release") {
            storeFile = rootProject.file(signProps.getProperty("storeFile"))
            storePassword = signProps.getProperty("storePassword")
            keyAlias = signProps.getProperty("keyAlias")
            keyPassword = signProps.getProperty("keyPassword")
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            if (canSign) signingConfig = signingConfigs.getByName("release")
        }
        debug {
            applicationIdSuffix = ""
            // тот же ключ, что у релиза: отладочная сборка ставится поверх без потери образов
            if (canSign) signingConfig = signingConfigs.getByName("release")
        }
    }

    // skinAssets/skins: the device skin themes bundled with the app (see VmThemes.skins)
    sourceSets["main"].assets.setSrcDirs(listOf(engineOut, legalAssetsDir, staticAssetsOut, file("src/main/skinAssets")))

    packaging {
        // исполняемые файлы движка лежат как lib*.so и должны распаковываться на диск
        jniLibs { useLegacyPackaging = true }
    }

    androidResources {
        noCompress += listOf("payload", "tar", "gz", "so", "img")
    }

    compileOptions {
        // java.nio.file, java.time, java.util.function below API 26 (the nio flavour of the library)
        isCoreLibraryDesugaringEnabled = true
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlin {
        compilerOptions {
            jvmTarget.set(org.jetbrains.kotlin.gradle.dsl.JvmTarget.JVM_17)
            optIn.add("androidx.compose.material3.ExperimentalMaterial3ExpressiveApi")
            optIn.add("androidx.compose.material3.ExperimentalMaterial3Api")
        }
    }
    buildFeatures { compose = true; buildConfig = true }
    lint { abortOnError = false; checkReleaseBuilds = false }
}

dependencies {
    val bom = platform("androidx.compose:compose-bom:2025.11.00")
    implementation(bom)
    implementation("androidx.core:core-ktx:1.17.0")
    implementation("androidx.activity:activity-compose:1.11.0")
    implementation("androidx.lifecycle:lifecycle-runtime-compose:2.9.4")
    implementation("androidx.lifecycle:lifecycle-viewmodel-compose:2.9.4")
    implementation("androidx.compose.ui:ui")
    // The last line with the Expressive components that sits on Compose 1.9 (minSdk 21): 1.5.0-alpha16 pulled in Compose 1.11,
    // which needs Android 6. strictly: the BOM would otherwise raise it to 1.4.0, which dropped those components
    implementation("androidx.compose.material3:material3") { version { strictly("1.4.0-alpha18") } }
    coreLibraryDesugaring("com.android.tools:desugar_jdk_libs_nio:2.1.5")
    implementation("androidx.compose.material:material-icons-extended")
    implementation("androidx.compose.ui:ui-tooling-preview")
    implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.10.2")
    implementation("org.tukaani:xz:1.10")
    implementation("org.apache.commons:commons-compress:1.28.0")
    implementation("com.github.junrar:junrar:8.1.1")
    implementation("org.brotli:dec:0.1.2")
    implementation("net.lingala.zip4j:zip4j:2.11.6")
    implementation("com.github.luben:zstd-jni:1.5.7-4@aar")
    implementation("org.anarres.lzo:lzo-commons:1.0.6")
    // "Import from clipboard": clones a firmware git repository (5.13 is the last JGit line for Java 8 / Android, no shallow fetch)
    implementation("org.eclipse.jgit:org.eclipse.jgit:5.13.3.202401111512-r")
    implementation("org.slf4j:slf4j-nop:1.7.36")   // JGit logs through SLF4J; without a binding it prints a warning at start
    debugImplementation("androidx.compose.ui:ui-tooling")
    testImplementation("junit:junit:4.13.2")
    testImplementation(kotlin("test"))
    testImplementation("org.json:json:20240303")   // the emulated Bluetooth store tests read and write JSON on the JVM
}

// The Expressive APIs the UI uses are public in this alpha only: 1.4.0 stable hid or removed them, and 1.5 needs Android 6.
// Forced, so that the Compose BOM or another library cannot raise it.
configurations.configureEach {
    resolutionStrategy.force(
        "androidx.compose.material3:material3:1.4.0-alpha18",
        "androidx.compose.material3:material3-android:1.4.0-alpha18",
    )
}

tasks.named("preBuild") { dependsOn(copyLegalNotices) }

tasks.register<Copy>("copyReleaseApks") {
    dependsOn("assembleRelease")
    val v = android.defaultConfig.versionName
    from(layout.buildDirectory.dir("outputs/apk/release")) {
        include("*.apk")
        rename { "AEmulator-Plus-app.aemu.plus.apk" }
    }
    into(rootProject.layout.projectDirectory.dir("release-apks/$v"))
}
