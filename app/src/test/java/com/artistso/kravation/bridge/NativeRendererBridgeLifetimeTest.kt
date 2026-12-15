package com.artistso.kravation.bridge

import java.lang.reflect.Modifier
import org.junit.Assert.assertTrue
import org.junit.Test

class NativeRendererBridgeLifetimeTest {
    @Test
    fun publicBridgeOperationsShareMonitorWithEngineDestruction() {
        // Loading a class literal does not construct a bridge or load the native
        // library. The buffer getter is the sole handle-free public property.
        val methods = NativeRendererBridge::class.java.declaredMethods.filter {
            Modifier.isPublic(it.modifiers) && !Modifier.isStatic(it.modifiers) &&
                !it.isSynthetic && it.name != "getGlThreadPointBuffer"
        }
        assertTrue(methods.any { it.name == "releaseEngine" })
        val unguarded = methods.filterNot { Modifier.isSynchronized(it.modifiers) }.map { it.name }
        assertTrue("Public bridge methods missing the lifetime monitor: $unguarded", unguarded.isEmpty())
    }
}
