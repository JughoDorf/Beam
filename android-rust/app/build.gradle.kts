import java.util.Properties

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.plugin.compose")
}

val targets = linkedMapOf(
    "arm64-v8a" to "aarch64-linux-android",
    "armeabi-v7a" to "armv7-linux-androideabi",
    "x86_64" to "x86_64-linux-android",
)
val ndkRevision = "29.0.14206865"
val androidApi = 26
val rustWorkspace = rootProject.layout.projectDirectory.dir("../rust")
val rustLibraries = layout.buildDirectory.dir("generated/beamRust/jniLibs")
val rustTarget = layout.buildDirectory.dir("beamRust/target")
val windowsHost = System.getProperty("os.name").startsWith("Windows", ignoreCase = true)

val signingFile = rootProject.file("keystore.properties")
val releaseProperties = Properties().apply {
    if (signingFile.isFile) signingFile.inputStream().use(::load)
}
fun signingValue(environment: String, property: String): String? =
    providers.environmentVariable(environment).orNull?.takeIf(String::isNotBlank)
        ?: releaseProperties.getProperty(property)?.takeIf(String::isNotBlank)

val releaseCredentials = listOf(
    signingValue("BEAM_ANDROID_KEYSTORE", "storeFile"),
    signingValue("BEAM_ANDROID_STORE_PASSWORD", "storePassword"),
    signingValue("BEAM_ANDROID_KEY_ALIAS", "keyAlias"),
    signingValue("BEAM_ANDROID_KEY_PASSWORD", "keyPassword"),
)
require(releaseCredentials.all { it == null } || releaseCredentials.all { it != null }) {
    "Provide the keystore path, store password, key alias and key password together."
}

android {
    namespace = "io.beam.android.rust"
    compileSdk = 35
    ndkVersion = ndkRevision

    defaultConfig {
        applicationId = "io.beam.android"
        minSdk = androidApi
        targetSdk = 35
        versionCode = 16
        versionName = "2.5.0"
        ndk.abiFilters += targets.keys
    }

    val releaseSigning = if (releaseCredentials.first() != null) {
        signingConfigs.create("beamRelease") {
            storeFile = rootProject.file(checkNotNull(releaseCredentials[0]))
            storePassword = releaseCredentials[1]
            keyAlias = releaseCredentials[2]
            keyPassword = releaseCredentials[3]
        }
    } else signingConfigs.getByName("debug")
    buildTypes.getByName("release") {
        isMinifyEnabled = true
        isShrinkResources = true
        signingConfig = releaseSigning
        proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
    }

    buildFeatures { compose = true }
    sourceSets.getByName("main").jniLibs.srcDir(rustLibraries.get().asFile)
}

val sdk = androidComponents.sdkComponents.sdkDirectory
val cargoInputs = files(
    fileTree(rootProject.layout.projectDirectory.dir("../client/moonlight-common-c/moonlight-common-c")) {
        include("src/**", "enet/**", "nanors/**", "reedsolomon/**")
    },
    fileTree(rustWorkspace) {
        include("beam-android-ffi/**", "beam-client-core/**", "beam-media/**", "beam-protocol/**", "wire/**", "Cargo.toml", "Cargo.lock")
        exclude("**/target/**")
    },
    fileTree(rootProject.layout.projectDirectory.dir("../common/rust-network")) {
        include("Cargo.toml", "src/**")
    },
)

val buildBeamRust = tasks.register("buildBeamRust") {
    group = "build"
    description = "Build the Beam JNI library for all three Android ABIs"
}

if (windowsHost) {
    // OpenSSL's GNU Make rules need POSIX-style paths. cargo-ndk 4.1 on
    // Windows emits paths with backslashes, which the make shell consumes.
    for ((abi, target) in targets) {
        val command = tasks.register<Exec>("cargoAndroid-$abi") {
            workingDir = rustWorkspace.asFile
            environment("OPENSSL_LIBS", "ssl:crypto")
            environment("OPENSSL_STATIC", "1")
            inputs.files(cargoInputs)
            inputs.property("ndkRevision", ndkRevision)
            inputs.property("androidApi", androidApi)
            outputs.file(rustTarget.map { it.file("$target/release/libbeam_android_ffi.so") })
            doFirst {
                val bin = sdk.get().dir("ndk/$ndkRevision/toolchains/llvm/prebuilt/windows-x86_64/bin")
                    .asFile.invariantSeparatorsPath
                val clang = "$bin/clang.exe"
                val clangTarget = if (abi == "armeabi-v7a") "armv7a-linux-androideabi" else target
                val triple = target.uppercase().replace('-', '_')
                environment("CARGO_TARGET_DIR", rustTarget.get().asFile.absolutePath)
                environment("CC_$target", clang)
                if (System.getenv("MAKEFLAGS").isNullOrBlank()) {
                    environment("MAKEFLAGS", "-j" + Runtime.getRuntime().availableProcessors().coerceIn(2, 8))
                }
                environment("AR_$target", "$bin/llvm-ar.exe")
                environment("RANLIB_$target", "$bin/llvm-ranlib.exe")
                environment("CFLAGS_$target", "--target=$clangTarget$androidApi")
                environment("CARGO_TARGET_${triple}_LINKER", clang)
                environment("CARGO_TARGET_${triple}_RUSTFLAGS", "-Clink-arg=--target=$clangTarget$androidApi")
            }
            commandLine("cargo", "+1.95.0", "build", "--release", "--locked", "--target", target, "-p", "beam-android-ffi")
        }
        val copy = tasks.register<Copy>("copyBeamRust-$abi") {
            dependsOn(command)
            from(rustTarget.map { it.file("$target/release/libbeam_android_ffi.so") })
            into(rustLibraries.map { it.dir(abi) })
        }
        buildBeamRust.configure { dependsOn(copy) }
    }
} else {
    val cargoNdk = tasks.register<Exec>("cargoNdkBeamRust") {
        workingDir = rustWorkspace.asFile
            environment("OPENSSL_LIBS", "ssl:crypto")
            environment("OPENSSL_STATIC", "1")
        inputs.files(cargoInputs)
        inputs.property("ndkRevision", ndkRevision)
        inputs.property("androidApi", androidApi)
        inputs.property("abis", targets.keys)
        outputs.dir(rustLibraries)
        doFirst {
            environment("ANDROID_NDK_HOME", sdk.get().dir("ndk/$ndkRevision").asFile.absolutePath)
            environment("CARGO_TARGET_DIR", rustTarget.get().asFile.absolutePath)
        }
        commandLine(
            listOf("cargo", "+1.95.0", "ndk", "--platform", androidApi.toString())
                + targets.keys.flatMap { listOf("-t", it) }
                + listOf("-o", rustLibraries.get().asFile.absolutePath, "build", "--release", "--locked", "-p", "beam-android-ffi"),
        )
    }
    buildBeamRust.configure { dependsOn(cargoNdk) }
}

tasks.named("preBuild").configure { dependsOn(buildBeamRust) }

dependencies {
    implementation(platform("androidx.compose:compose-bom:2025.05.01"))
    implementation("androidx.activity:activity-compose:1.10.1")
    implementation("androidx.compose.foundation:foundation")
    implementation("androidx.compose.material3:material3")
    implementation("androidx.lifecycle:lifecycle-runtime-ktx:2.9.0")
    testImplementation("junit:junit:4.13.2")
}

