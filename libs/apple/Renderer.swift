import CoreVideo
import Metal
import QuartzCore

/// Draws the guest's screen and pointer. The screen is exact tiles, with video on the tiles that show it.
final class Renderer {
    let device: MTLDevice
    private let queue: MTLCommandQueue
    private let screenPipe, cursorPipe, composePipe: MTLRenderPipelineState
    private let sampler: MTLSamplerState
    private var screen: MTLTexture? // the exact tiles
    private var whole: MTLTexture? // tiles and video together
    private var textures: CVMetalTextureCache?
    private var video: (luma: CVMetalTexture, chroma: CVMetalTexture)?
    private var owner: MTLBuffer? // 1 for each tile that shows video
    private var columns: UInt32 = 0
    private var stale = false // `whole` is behind
    private let cursor: MTLTexture
    private(set) var size = CGSize.zero
    var cursorVisible = false
    var hot = CGPoint.zero

    init?() {
        guard let d = MTLCreateSystemDefaultDevice(), let q = d.makeCommandQueue(), let lib = d.makeDefaultLibrary() else { return nil }
        func pipe(_ f: String, blend: Bool) -> MTLRenderPipelineState? {
            let p = MTLRenderPipelineDescriptor()
            p.vertexFunction = lib.makeFunction(name: "quad_vertex")
            p.fragmentFunction = lib.makeFunction(name: f)
            let c = p.colorAttachments[0]!
            c.pixelFormat = .bgra8Unorm
            if blend {
                c.isBlendingEnabled = true
                // Linux pointer images are premultiplied.
                c.sourceRGBBlendFactor = .one
                c.destinationRGBBlendFactor = .oneMinusSourceAlpha
                c.sourceAlphaBlendFactor = .one
                c.destinationAlphaBlendFactor = .oneMinusSourceAlpha
            }
            return try? d.makeRenderPipelineState(descriptor: p)
        }
        let s = MTLSamplerDescriptor()
        s.minFilter = .linear
        s.magFilter = .linear
        let t = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .bgra8Unorm, width: 64, height: 64, mipmapped: false)
        guard let a = pipe("screen_fragment", blend: false), let b = pipe("cursor_fragment", blend: true), let c = pipe("compose_fragment", blend: false),
              let sm = d.makeSamplerState(descriptor: s), let ct = d.makeTexture(descriptor: t) else { return nil }
        device = d; queue = q; screenPipe = a; cursorPipe = b; composePipe = c; sampler = sm; cursor = ct
        CVMetalTextureCacheCreate(nil, nil, d, nil, &textures)
    }

    /// A new session can have the same resolution but a different picture.
    func reset() {
        discardFrame()
        cursorVisible = false
        hot = .zero
    }

    /// A resolution change need not resend the cursor.
    func discardFrame() {
        screen = nil
        whole = nil
        video = nil
        owner = nil
        if let textures { CVMetalTextureCacheFlush(textures, 0) }
        stale = false
        size = .zero
    }

    func upload(_ f: VeinFrame) -> Bool {
        let w = Int(f.width), h = Int(f.height), stride = w * 4
        var area = MTLRegionMake2D(Int(f.x0), Int(f.y0), Int(f.x1 - f.x0), Int(f.y1 - f.y0))
        if screen?.width != w || screen?.height != h {
            let t = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .bgra8Unorm, width: w, height: h, mipmapped: false)
            screen = device.makeTexture(descriptor: t)
            whole = nil
            size = CGSize(width: w, height: h)
            area = MTLRegionMake2D(0, 0, w, h)
        }
        guard let screen else { return false }
        if area.size.width > 0, area.size.height > 0 {
            screen.replace(region: area, mipmapLevel: 0, withBytes: f.pixels + area.origin.y * stride + area.origin.x * 4, bytesPerRow: stride)
        }
        if f.video_count == 0 {
            video = nil
            owner = nil
            stale = false
            return true
        }
        // Tile-only sessions don't need a second, full-size render target.
        if whole == nil {
            let t = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .bgra8Unorm, width: w, height: h, mipmapped: false)
            t.usage = [.shaderRead, .renderTarget]
            t.storageMode = .private
            whole = device.makeTexture(descriptor: t)
        }
        guard whole != nil, let image = f.video, let map = f.video_tiles else { return false }
        let b = Unmanaged<CVPixelBuffer>.fromOpaque(image).takeUnretainedValue()
        guard let luma = plane(b, 0, .r8Unorm), let chroma = plane(b, 1, .rg8Unorm) else { return false }
        video = (luma, chroma)
        // A new buffer each time: the graphics chip may still be reading the last one.
        owner = device.makeBuffer(bytes: map, length: Int(f.cols * f.rows))
        columns = f.cols
        stale = true
        return owner != nil
    }

    private func plane(_ b: CVPixelBuffer, _ i: Int, _ format: MTLPixelFormat) -> CVMetalTexture? {
        guard let textures else { return nil }
        var t: CVMetalTexture?
        CVMetalTextureCacheCreateTextureFromImage(nil, textures, b, nil, format, CVPixelBufferGetWidthOfPlane(b, i), CVPixelBufferGetHeightOfPlane(b, i), i, &t)
        return t
    }

    /// Puts tiles and video into one picture at the guest's size, so zooming filters across their borders.
    private func compose(_ buf: MTLCommandBuffer) -> Bool {
        guard stale else { return true }
        guard let video, let screen, let whole, let owner,
              let y = CVMetalTextureGetTexture(video.luma), let c = CVMetalTextureGetTexture(video.chroma) else { return false }
        let pass = MTLRenderPassDescriptor()
        pass.colorAttachments[0].texture = whole
        pass.colorAttachments[0].loadAction = .dontCare
        pass.colorAttachments[0].storeAction = .store
        guard let e = buf.makeRenderCommandEncoder(descriptor: pass) else { return false }
        var all = SIMD4<Float>(-1, 1, 2, 2)
        e.setRenderPipelineState(composePipe)
        e.setVertexBytes(&all, length: 16, index: 0)
        e.setFragmentTexture(screen, index: 0)
        e.setFragmentTexture(y, index: 1)
        e.setFragmentTexture(c, index: 2)
        e.setFragmentBuffer(owner, offset: 0, index: 0)
        e.setFragmentBytes(&columns, length: 4, index: 1)
        e.setFragmentSamplerState(sampler, index: 0)
        e.drawPrimitives(type: .triangleStrip, vertexStart: 0, vertexCount: 4)
        e.endEncoding()
        // The decoder may reuse the picture's memory once these go.
        buf.addCompletedHandler { _ in withExtendedLifetime(video) {} }
        return true
    }

    func setCursor(_ bgra: [UInt8]) {
        cursor.replace(region: MTLRegionMake2D(0, 0, 64, 64), mipmapLevel: 0, withBytes: bgra, bytesPerRow: 256)
    }

    /// `frame` and `cursorFrame` are in points inside `bounds`.
    func draw(_ layer: CAMetalLayer, bounds: CGSize, frame: CGRect, cursorFrame: CGRect) -> Bool {
        guard bounds.width > 0, bounds.height > 0, !frame.isEmpty,
              let drawable = layer.nextDrawable(), let buf = queue.makeCommandBuffer(),
              paint(drawable.texture, buf, bounds, frame, cursorFrame) else { return false }
        buf.present(drawable)
        buf.commit()
        return true
    }

    #if DEBUG
    func picture(_ size: CGSize, bounds: CGSize, frame: CGRect) -> CGImage? {
        let d = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .bgra8Unorm, width: Int(size.width), height: Int(size.height), mipmapped: false)
        d.usage = .renderTarget
        d.storageMode = .shared
        guard let t = device.makeTexture(descriptor: d), let buf = queue.makeCommandBuffer() else { return nil }
        guard paint(t, buf, bounds, frame, .zero) else { return nil }
        buf.commit()
        buf.waitUntilCompleted()
        var px = [UInt8](repeating: 0, count: t.width * t.height * 4)
        t.getBytes(&px, bytesPerRow: t.width * 4, from: MTLRegionMake2D(0, 0, t.width, t.height), mipmapLevel: 0)
        return CGContext(data: &px, width: t.width, height: t.height, bitsPerComponent: 8, bytesPerRow: t.width * 4, space: CGColorSpace(name: CGColorSpace.sRGB)!,
                         bitmapInfo: CGImageAlphaInfo.noneSkipFirst.rawValue | CGBitmapInfo.byteOrder32Little.rawValue)?.makeImage()
    }
    #endif

    private func paint(_ to: MTLTexture, _ buf: MTLCommandBuffer, _ bounds: CGSize, _ frame: CGRect, _ cursorFrame: CGRect) -> Bool {
        guard let picture = video == nil ? screen : whole, compose(buf) else { return false }
        let pass = MTLRenderPassDescriptor()
        pass.colorAttachments[0].texture = to
        pass.colorAttachments[0].loadAction = .clear
        pass.colorAttachments[0].storeAction = .store
        pass.colorAttachments[0].clearColor = MTLClearColor(red: 0, green: 0, blue: 0, alpha: 1)
        guard let e = buf.makeRenderCommandEncoder(descriptor: pass) else { return false }
        func quad(_ r: CGRect, _ pipe: MTLRenderPipelineState, _ t: MTLTexture) {
            var v = SIMD4<Float>(Float(r.minX / bounds.width * 2 - 1), Float(1 - r.minY / bounds.height * 2),
                                 Float(r.width / bounds.width * 2), Float(r.height / bounds.height * 2))
            e.setRenderPipelineState(pipe)
            e.setVertexBytes(&v, length: 16, index: 0)
            e.setFragmentTexture(t, index: 0)
            e.setFragmentSamplerState(sampler, index: 0)
            e.drawPrimitives(type: .triangleStrip, vertexStart: 0, vertexCount: 4)
        }
        quad(frame, screenPipe, picture)
        if cursorVisible && !cursorFrame.isEmpty { quad(cursorFrame, cursorPipe, cursor) }
        e.endEncoding()
        stale = false
        return true
    }
}
