package com.artistso.kravation.input

// The GL thread may have commands queued when the main thread pauses playback.
// A session token invalidates queued commands; the lock also makes stop wait
// until a command already executing has finished changing the selected layer.
internal class FlipbookPlaybackGate {
    private var generation = 0L
    private var playing = false

    @Synchronized fun setPlaying(value: Boolean) {
        if (playing != value) generation++
        playing = value
    }

    @Synchronized fun token(): Long? = if (playing) generation else null

    @Synchronized fun runIfCurrent(token: Long, action: () -> Boolean): Boolean =
        if (playing && generation == token) action() else false
}
