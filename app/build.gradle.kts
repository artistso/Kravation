plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
    id("org.jetbrains.kotlin.plugin.compose")
}

android {
    namespace = "com.artistso.kravation"
    compileSdk = 35
    ndkVersion = "27.2.12479018"

    defaultConfig {
        applicationId = "com.artistso.kravation"
        minSdk = 29 // Required for native AHardwareBuffer & Vulkan 1.1+ external memory
        targetSdk = 35
        versionCode = 26
        versionName = "0.8.6-cel-switch-foundation"

        ndk {
            // Target modern ARM64 Android tablets (Galaxy Tab S, Pixel Tablet, OnePlus Pad)
            abiFilters += listOf("arm64-v8a")
        }

        externalNativeBuild {
            cmake {
                cppFlags += listOf("-std=c++20", "-O3", "-fno-exceptions", "-fno-rtti")
                arguments += listOf("-DANDROID_STL=c++_shared")
            }
        }

        buildConfigField("String", "GIT_SHA", "\"${resolveGitSha(rootProject.projectDir)}\"")
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }

    buildFeatures {
        compose = true
        buildConfig = true
    }

    sourceSets.getByName("main").assets.srcDir(
        layout.buildDirectory.dir("generated/spirvAssets")
    )

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    kotlinOptions {
        jvmTarget = "17"
    }

    // Keep quantized AI models & SPIR-V shaders uncompressed for zero-copy mmap loading
    androidResources {
        noCompress += listOf("tflite", "litertlm", "spv", "artbrush")
    }
}

val validateShadersWithGlslang by tasks.registering {
    group = "verification"
    description = "Validates all Vulkan and GLES shaders(.vert/.frag/.comp) with glslangValidator."

    val vulkanShaderDir = file("src/main/shaders")
    val glesShaderDir = file("src/main/assets/shaders")
    val validationOutDir = layout.buildDirectory.dir("intermediates/glslang_validation")
    val spirvAssetDir = layout.buildDirectory.dir("generated/spirvAssets/shaders")

    inputs.dir(vulkanShaderDir)
    inputs.dir(glesShaderDir)
    outputs.dir(validationOutDir)
    outputs.dir(spirvAssetDir)

    doLast {
        val outDir = validationOutDir.get().asFile.apply { mkdirs() }
        val spirvDir = spirvAssetDir.get().asFile.apply { mkdirs() }

        val vulkanShaders = vulkanShaderDir.listFiles()
            ?.filter { it.isFile && it.extension in setOf("vert", "frag", "comp") }
            ?.sortedBy { it.name }
            .orEmpty()

        val glesShaders = glesShaderDir.listFiles()
            ?.filter { it.isFile && it.extension in setOf("vert", "frag", "comp") }
            ?.sortedBy { it.name }
            .orEmpty()

        for (shader in vulkanShaders) {
            val outSpv = File(spirvDir, "${shader.name}.spv")
            val proc = ProcessBuilder(
                "glslangValidator", "-V", shader.absolutePath, "-o", outSpv.absolutePath
            ).redirectErrorStream(true).start()
            val output = proc.inputStream.bufferedReader().readText()
            if (proc.waitFor() != 0) {
                throw GradleException("glslangValidator Vulkan check failed for ${shader.name}:\n$output")
            }
        }

        for (shader in glesShaders) {
            val proc = ProcessBuilder(
                "glslangValidator", shader.absolutePath
            ).redirectErrorStream(true).start()
            val output = proc.inputStream.bufferedReader().readText()
            if (proc.waitFor() != 0) {
                throw GradleException("glslangValidator GLES check failed for ${shader.name}:\n$output")
            }
        }

        File(outDir, "validated.stamp").writeText(
            "Validated ${vulkanShaders.size} Vulkan + ${glesShaders.size} GLES shaders\n"
        )
    }
}

tasks.named("preBuild") {
    dependsOn(validateShadersWithGlslang)
}

tasks.matching { it.name == "mergeDebugAssets" || it.name == "mergeReleaseAssets" }.configureEach {
    dependsOn(validateShadersWithGlslang)
}

dependencies {
    testImplementation("junit:junit:4.13.2")

    // Jetpack Compose BOM & Material 3
    val composeBom = platform("androidx.compose:compose-bom:2025.02.00")
    implementation(composeBom)
    implementation("androidx.compose.ui:ui")
    implementation("androidx.compose.material3:material3")
    implementation("androidx.compose.material:material-icons-extended")
    implementation("androidx.core:core-ktx:1.15.0")
    implementation("androidx.activity:activity-compose:1.10.0")
    implementation("androidx.lifecycle:lifecycle-runtime-compose:2.8.7")

    // Phase 1 Core: Low-Latency Front-Buffered Rendering & Stylus Kalman Prediction
    implementation("androidx.graphics:graphics-core:1.0.4")
    implementation("androidx.input:input-motionprediction:1.0.0-beta01")

    // Gallery Thumbnails & Procreate Binary Plist Importer
    implementation("io.coil-kt:coil-compose:2.7.0")
    implementation("com.googlecode.plist:dd-plist:1.28")

    // On-Device NPU/GPU Inference (Google AI Edge LiteRT)
    implementation("com.google.ai.edge.litert:litert:1.4.0")
    implementation("com.google.ai.edge.litert:litert-gpu:1.4.0")
}

fun resolveGitSha(projectDir: File): String {
    return try {
        val proc = ProcessBuilder("git", "rev-parse", "--short=12", "HEAD")
            .directory(projectDir)
            .redirectErrorStream(true)
            .start()
        val text = proc.inputStream.bufferedReader().readText().trim()
        if (proc.waitFor() == 0 && text.matches(Regex("[0-9a-fA-F]{7,40}"))) text else "unknown"
    } catch (_: Exception) {
        "unknown"
    }
}
