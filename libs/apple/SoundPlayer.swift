import AVFoundation

/// Plays the guest's sound. Stop it before its client closes.
final class SoundPlayer {
    private var engine: AVAudioEngine?
    private var observers: [NSObjectProtocol] = []
    private var client: OpaquePointer?

    func start(_ c: OpaquePointer) {
        stop()
        client = c
        #if os(iOS)
        let s = AVAudioSession.sharedInstance()
        // Music from another app keeps playing.
        try? s.setCategory(.playback, options: .mixWithOthers)
        try? s.setPreferredIOBufferDuration(0.005)
        try? s.setActive(true)
        observers.append(NotificationCenter.default.addObserver(forName: AVAudioSession.interruptionNotification, object: nil, queue: .main) { [weak self] n in
            let kind = n.userInfo?[AVAudioSessionInterruptionTypeKey] as? UInt
            if kind == AVAudioSession.InterruptionType.ended.rawValue { self?.run() }
        })
        #endif
        // Headphones came or went.
        observers.append(NotificationCenter.default.addObserver(forName: .AVAudioEngineConfigurationChange, object: nil, queue: .main) { [weak self] n in
            guard let self, n.object as? AVAudioEngine === self.engine else { return }
            self.run()
        })
        run()
    }

    private func run() {
        engine?.stop()
        engine = nil
        guard let c = client, let format = AVAudioFormat(standardFormatWithSampleRate: 48000, channels: 2) else { return }
        let e = AVAudioEngine()
        let source = AVAudioSourceNode(format: format) { _, _, frames, list in
            let b = UnsafeMutableAudioBufferListPointer(list)
            guard b.count == 2, let l = b[0].mData?.assumingMemoryBound(to: Float.self), let r = b[1].mData?.assumingMemoryBound(to: Float.self) else { return noErr }
            vein_sound(c, l, r, frames)
            return noErr
        }
        e.attach(source)
        e.connect(source, to: e.mainMixerNode, format: format)
        do { try e.start() } catch { return }
        engine = e
    }

    func stop() {
        observers.forEach(NotificationCenter.default.removeObserver)
        observers = []
        engine?.stop()
        engine = nil
        client = nil
    }

    deinit { stop() }
}
