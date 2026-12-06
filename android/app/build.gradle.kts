plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
    id("com.chaquo.python")
}

android {
    namespace = "com.hcode91.pocketpear"
    compileSdk = 34

    defaultConfig {
        applicationId = "com.hcode91.pocketpear"
        minSdk = 26
        targetSdk = 34
        // CI sets APP_VERSION for a release (0.1.0-alpha); other builds are 0.1.<run>-dev.
        versionCode = (System.getenv("GITHUB_RUN_NUMBER") ?: "1").toInt()
        versionName = (System.getenv("APP_VERSION")?.takeIf { it.isNotBlank() } ?: "0.1.${System.getenv("GITHUB_RUN_NUMBER") ?: "0"}-dev").removePrefix("v")
        ndk { abiFilters += listOf("arm64-v8a") }
    }

    signingConfigs {
        // Test builds: a fixed key kept in the repo, so each CI build installs over the last.
        create("shared") {
            storeFile = file("pocketpear-debug.keystore")
            storePassword = "pocketpear"
            keyAlias = "pocketpear"
            keyPassword = "pocketpear"
        }
        // Releases: the private release key, given to CI as a secret (never in the repo).
        val releaseStore = System.getenv("POCKETPEAR_KEYSTORE")
        if (releaseStore != null) create("release") {
            storeFile = file(releaseStore)
            storePassword = System.getenv("POCKETPEAR_KEYSTORE_PASSWORD")
            keyAlias = "pocketpear"
            keyPassword = System.getenv("POCKETPEAR_KEYSTORE_PASSWORD")
        }
    }
    buildTypes {
        getByName("debug") { signingConfig = signingConfigs.getByName("shared") }
        getByName("release") {
            isMinifyEnabled = false
            signingConfig = signingConfigs.findByName("release") ?: signingConfigs.getByName("shared")
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
    packaging { jniLibs { useLegacyPackaging = true } }
    // Compile to Native: cpu.h, the header the game's generated code is compiled with
    sourceSets { getByName("main") { assets.srcDir(layout.buildDirectory.dir("native-abi")) } }
}

val copyNativeAbi by tasks.registering(Copy::class) {
    from("../../native/recomp/cpu.h")
    into(layout.buildDirectory.dir("native-abi/native"))
}
tasks.named("preBuild") { dependsOn(copyNativeAbi) }

chaquopy {
    defaultConfig {
        version = "3.13"
        pip {
            install("numpy")
            install("pillow")
        }
        // The .pyc step needs a host Python of the same version; skip it so any build machine works.
        pyc { src = false }
    }
    sourceSets {
        getByName("main") {
            // The emulator itself is the prototype, shared with the desktop runs.
            srcDir("../../prototype")
            // Unicorn's Python binding, copied in from the Unicorn source by the build (see README).
            srcDir("build/unicorn-python")
            // Compile to Native: the recompiler
            srcDir("../../native/recomp")
        }
    }
}
