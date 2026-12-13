package com.artistso.kravation

import android.app.Application
import com.artistso.kravation.debug.KravationDebugger

class KravationApp : Application() {
    override fun onCreate() {
        super.onCreate()
        KravationDebugger.install(this)
    }
}
