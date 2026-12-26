import javax.inject.Inject

plugins {
    id("com.android.application")
}

/** The programs of our own that run inside Windows, built for it and carried in the APK. */
abstract class WindowsPrograms : DefaultTask() {
    @get:InputDirectory
    abstract val sources: DirectoryProperty

    @get:InputFile
    abstract val script: RegularFileProperty

    @get:OutputDirectory
    abstract val output: DirectoryProperty

    @get:Inject
    abstract val commands: ExecOperations

    @TaskAction
    fun build() {
        commands.exec { commandLine(script.get().asFile.path, output.get().asFile.path) }
    }
}

/** Deviant's own Direct3D for 64-bit and 32-bit games. */
abstract class Direct3D : DefaultTask() {
    @get:InputDirectory
    abstract val sources: DirectoryProperty

    @get:InputFile
    abstract val script: RegularFileProperty

    @get:OutputDirectory
    abstract val output: DirectoryProperty

    @get:Inject
    abstract val commands: ExecOperations

    @TaskAction
    fun build() {
        commands.exec { commandLine(script.get().asFile.path, output.dir("d3d").get().asFile.path, "arm64ec", "i386") }
    }
}

/** Deviant's own translator of x86 instructions, as libraries for Wine. */
abstract class Translator : DefaultTask() {
    @get:InputDirectory
    abstract val sources: DirectoryProperty

    @get:InputFile
    abstract val script: RegularFileProperty

    @get:OutputDirectory
    abstract val output: DirectoryProperty

    @get:Inject
    abstract val commands: ExecOperations

    @TaskAction
    fun build() {
        commands.exec { commandLine(script.get().asFile.path, output.dir("cpu").get().asFile.path) }
    }
}

/** Deviant's own engine for C#, and the program that finds out whether it could run a game. */
abstract class CSharp : DefaultTask() {
    @get:InputDirectory
    abstract val sources: DirectoryProperty

    @get:InputFile
    abstract val script: RegularFileProperty

    @get:OutputDirectory
    abstract val output: DirectoryProperty

    @get:Inject
    abstract val commands: ExecOperations

    @TaskAction
    fun build() {
        commands.exec { commandLine(script.get().asFile.path, "windows", temporaryDir.path) }
        // The rest of what it makes is for tests.
        for (name in listOf("mono-2.0-bdwgc.dll", "clr-prepare.exe")) {
            temporaryDir.resolve(name).copyTo(output.file("clr/$name").get().asFile, overwrite = true)
        }
    }
}

/** Deviant's own light Steam, as the libraries that games look for. */
abstract class LightSteam : DefaultTask() {
    @get:InputDirectory
    abstract val sources: DirectoryProperty

    @get:InputFile
    abstract val script: RegularFileProperty

    @get:OutputDirectory
    abstract val output: DirectoryProperty

    @get:Inject
    abstract val commands: ExecOperations

    @TaskAction
    fun build() {
        commands.exec { commandLine(script.get().asFile.path, output.dir("steam").get().asFile.path, "arm64ec", "i386") }
    }
}

val direct3d = tasks.register<Direct3D>("direct3d") {
    sources.set(file("../native/d3d"))
    script.set(file("../tools/d3d.sh"))
}

val translator = tasks.register<Translator>("translator") {
    sources.set(file("../native/cpu/src"))
    script.set(file("../tools/cpu.sh"))
    // All of these unpack the same compiler.
    mustRunAfter(direct3d)
}

val windowsPrograms = tasks.register<WindowsPrograms>("windowsPrograms") {
    sources.set(file("../native/steam-signin"))
    script.set(file("../tools/steam.sh"))
    mustRunAfter(direct3d, translator)
}

val csharp = tasks.register<CSharp>("csharp") {
    sources.set(file("../native/clr"))
    script.set(file("../tools/clr.sh"))
    mustRunAfter(direct3d, translator, windowsPrograms)
}

val lightSteam = tasks.register<LightSteam>("lightSteam") {
    sources.set(file("../native/steam"))
    script.set(file("../tools/steamclient.sh"))
    mustRunAfter(direct3d, translator, windowsPrograms, csharp)
}

androidComponents.onVariants { variant ->
    variant.sources.assets?.addGeneratedSourceDirectory(windowsPrograms, WindowsPrograms::output)
    variant.sources.assets?.addGeneratedSourceDirectory(direct3d, Direct3D::output)
    variant.sources.assets?.addGeneratedSourceDirectory(translator, Translator::output)
    variant.sources.assets?.addGeneratedSourceDirectory(csharp, CSharp::output)
    variant.sources.assets?.addGeneratedSourceDirectory(lightSteam, LightSteam::output)
}

android {
    namespace = "app.gamedeck"
    compileSdk = 36

    defaultConfig {
        applicationId = "app.gamedeck"
        // What runs Windows programs is built for Android 11.
        minSdk = 30
        targetSdk = 36
        // Android only updates an app to a higher version code, so it follows the CI run number.
        val build = 102 + (System.getenv("GITHUB_RUN_NUMBER")?.toInt() ?: 0)
        versionCode = build
        // Shown to the player, so that one build can be told from the next.
        versionName = "0.10.$build"
        // Only what runs Windows programs is native code of our own, and that needs a 64-bit ARM phone.
        externalNativeBuild.cmake.abiFilters("arm64-v8a")
    }

    externalNativeBuild.cmake {
        path = file("../native/bcn/CMakeLists.txt")
        version = "3.22.1"
    }

    // Updates keep the app's data only when every build is signed with the same key.
    signingConfigs {
        System.getenv("SIGNING_KEYSTORE")?.let { path ->
            create("stable") {
                storeFile = file(path)
                storeType = "PKCS12"
                storePassword = System.getenv("SIGNING_PASSWORD")
                keyAlias = "gamedeck"
                keyPassword = System.getenv("SIGNING_PASSWORD")
            }
        }
    }

    // Libraries ship the same metadata files for desktop Java, which the app does not use.
    packaging {
        // Wine loads our library by its path, so it has to be a real file on the phone.
        jniLibs.useLegacyPackaging = true
        // The app does its work only on 64-bit ARM.
        jniLibs.excludes += setOf("lib/x86/**", "lib/x86_64/**", "lib/armeabi-v7a/**")
        resources.excludes += setOf(
            "META-INF/versions/**", "META-INF/*.kotlin_module", "META-INF/INDEX.LIST", "META-INF/DEPENDENCIES",
            // What the messages of Steam were made from, and words for a check of certificates that is not done here.
            "**/*.proto", "org/bouncycastle/x509/**", "DebugProbesKt.bin",
        )
    }

    buildTypes {
        release {
            isMinifyEnabled = true
            isShrinkResources = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
            // Without the key (a fork, a local build) the APK cannot update an installed one.
            signingConfig = signingConfigs.findByName("stable") ?: signingConfigs.getByName("debug")
        }
        // What the device test runs: the app as it is given out, with everything unused left out of
        // it, but open to the test.
        create("checked") {
            initWith(getByName("release"))
            isDebuggable = true
            signingConfig = signingConfigs.getByName("debug")
        }
    }

    sourceSets["checked"].setRoot("src/debug")
}

dependencies {
    implementation("com.google.zxing:core:3.5.4")
    // Runs the app's look in Steam's pages before their own scripts.
    implementation("androidx.webkit:webkit:1.12.1")
    // Hands baseline-prof.txt to Android on phones that got the app from no store.
    implementation("androidx.profileinstaller:profileinstaller:1.4.1")
    // The pull that fetches a screen anew.
    implementation("androidx.swiperefreshlayout:swiperefreshlayout:1.1.0")
    // Steam's network protocol, with the parts it needs for unpacking and decrypting game files.
    implementation("in.dragonbra:javasteam:1.8.0")
    implementation("com.google.protobuf:protobuf-java:4.31.1")
    implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.10.2")
    implementation("org.bouncycastle:bcprov-jdk18on:1.87")
    implementation("com.github.luben:zstd-jni:1.5.7-6@aar")
    implementation("org.tukaani:xz:1.12")
}
