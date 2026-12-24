// Draws an app's icon and its Top Shelf pictures as PNGs. Compiled together with the app's own icon.swift, which says
// what is drawn: `let icon = Icon(...)`, in layers, from back to front.   make-icon OUTDIR TITLE
//
// After Apple's Human Interface Guidelines for tvOS: one simple centred shape, no words, an opaque background that fills
// the picture (the system rounds the corners), and separate layers, which tvOS moves against each other in focus.
// Don't take SF Symbols for an icon, nor somebody else's logo: their licences don't allow it.
//
// A drawing has its origin in the middle, x to the right, y DOWN, and is 1280 x 768; keep what matters within
// 900 x 560, since the picture is enlarged in focus.
import AppKit

struct Icon {
    let top: Int, bottom: Int                       // the background's colours, 0xrrggbb
    var glow = 0xffffff                             // a soft light from above, behind everything
    var behind: (CGContext) -> Void = { _ in }      // more of the background: quiet, it may be cut off
    var shelved = true                              // is `behind` for the Top Shelf too?
    let layers: [(CGContext) -> Void]               // one to four
}

func rgb(_ hex: Int, _ alpha: CGFloat = 1) -> CGColor {
    CGColor(srgbRed: CGFloat(hex >> 16 & 255) / 255, green: CGFloat(hex >> 8 & 255) / 255, blue: CGFloat(hex & 255) / 255, alpha: alpha)
}

func box(_ x: CGFloat, _ y: CGFloat, _ w: CGFloat, _ h: CGFloat, _ r: CGFloat) -> CGPath {     // x, y: its middle
    CGPath(roundedRect: CGRect(x: x - w / 2, y: y - h / 2, width: w, height: h), cornerWidth: r, cornerHeight: r, transform: nil)
}

func disc(_ x: CGFloat, _ y: CGFloat, _ r: CGFloat) -> CGPath {
    CGPath(ellipseIn: CGRect(x: x - r, y: y - r, width: 2 * r, height: 2 * r), transform: nil)
}

/// A closed shape with its corners rounded.
func polygon(_ p: [(CGFloat, CGFloat)], _ r: CGFloat) -> CGPath {
    let q = p.map { CGPoint(x: $0.0, y: $0.1) }, path = CGMutablePath(), n = q.count
    path.move(to: CGPoint(x: (q[n - 1].x + q[0].x) / 2, y: (q[n - 1].y + q[0].y) / 2))
    for i in 0..<n { path.addArc(tangent1End: q[i], tangent2End: q[(i + 1) % n], radius: r) }
    path.closeSubpath()
    return path
}

extension CGContext {
    private func gradient(_ a: CGColor, _ b: CGColor) -> CGGradient {
        CGGradient(colorsSpace: CGColorSpace(name: CGColorSpace.sRGB)!, colors: [a, b] as CFArray, locations: [0, 1])!
    }

    /// Filled from one colour at the top to another at the bottom, with a light upper edge and, if asked, a soft shadow.
    func shape(_ p: CGPath, _ top: CGColor, _ bottom: CGColor, edge: CGFloat = 0, shadow: CGFloat = 0) {
        let b = p.boundingBoxOfPath
        if shadow > 0 {
            // (a shadow's offset and blur are in pixels, whatever the context's scale)
            let s = abs(ctm.a)
            saveGState()
            setShadow(offset: CGSize(width: 0, height: -16 * s), blur: 44 * s, color: rgb(0, shadow))
            addPath(p); setFillColor(bottom.copy(alpha: 1)!); fillPath()
            restoreGState()
        }
        saveGState()
        addPath(p); clip()
        drawLinearGradient(gradient(top, bottom), start: CGPoint(x: 0, y: b.minY), end: CGPoint(x: 0, y: b.maxY), options: [])
        if edge > 0 {
            let line = p.copy(strokingWithWidth: 10, lineCap: .round, lineJoin: .round, miterLimit: 1)
            addPath(line); clip()
            drawLinearGradient(gradient(rgb(0xffffff, edge), rgb(0xffffff, 0)), start: CGPoint(x: 0, y: b.minY),
                               end: CGPoint(x: 0, y: b.midY), options: [])
        }
        restoreGState()
    }

    func shape(_ p: CGPath, _ c: CGColor) { addPath(p); setFillColor(c); fillPath() }

    func line(_ p: CGPath, _ width: CGFloat, _ top: CGColor, _ bottom: CGColor, shadow: CGFloat = 0) {
        shape(p.copy(strokingWithWidth: width, lineCap: .round, lineJoin: .round, miterLimit: 1), top, bottom, shadow: shadow)
    }

    func background(_ i: Icon, _ w: CGFloat, _ h: CGFloat) {
        drawLinearGradient(gradient(rgb(i.top), rgb(i.bottom)), start: CGPoint(x: 0, y: -h / 2), end: CGPoint(x: 0, y: h / 2), options: [])
        drawRadialGradient(gradient(rgb(i.glow, 0.30), rgb(i.glow, 0)), startCenter: CGPoint(x: 0, y: -h * 0.55), startRadius: 0,
                           endCenter: CGPoint(x: 0, y: -h * 0.55), endRadius: h * 1.1, options: [])
    }
}

@main
struct Main {
    static let out = CommandLine.arguments[1], title = CommandLine.arguments[2]

    /// w, h: pixels; high: how many of the drawing's units that height is
    static func png(_ name: String, _ w: Int, _ h: Int, high: CGFloat = 768, _ draw: (CGContext) -> Void) {
        let c = CGContext(data: nil, width: w, height: h, bitsPerComponent: 8, bytesPerRow: 0,
                          space: CGColorSpace(name: CGColorSpace.sRGB)!, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
        let s = CGFloat(h) / high
        c.translateBy(x: CGFloat(w) / 2, y: CGFloat(h) / 2)
        c.scaleBy(x: s, y: -s)
        draw(c)
        let rep = NSBitmapImageRep(cgImage: c.makeImage()!)
        try! rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: "\(out)/\(name).png"))
    }

    static func main() {
        for (name, w, h) in [("small", 400, 240), ("small@2x", 800, 480), ("large", 1280, 768)] {
            png("0-\(name)", w, h) { $0.background(icon, 1280, 768); icon.behind($0) }
            for (i, layer) in icon.layers.enumerated() { png("\(i + 1)-\(name)", w, h, layer) }
        }
        // The Top Shelf: the same picture beside the app's name, 1080 units high here
        for (name, w, h) in [("shelf", 1920, 720), ("shelf@2x", 3840, 1440), ("shelfwide", 2320, 720), ("shelfwide@2x", 4640, 1440)] {
            png(name, w, h, high: 1080) { c in
                let wide = CGFloat(w) / CGFloat(h) * 1080
                let words = NSAttributedString(string: title, attributes: [
                    .font: NSFont.systemFont(ofSize: 200, weight: .bold), .foregroundColor: NSColor.white, .kern: -3])
                let b = words.size(), art: CGFloat = 900, gap: CGFloat = 40, left = -(art + gap + b.width) / 2
                c.background(icon, wide, 1080)
                c.saveGState()
                c.scaleBy(x: wide / 1280, y: wide / 1280)
                if icon.shelved { icon.behind(c) }
                c.restoreGState()
                c.saveGState()
                c.translateBy(x: left + art / 2, y: 0)
                c.scaleBy(x: 1.3, y: 1.3)
                for layer in icon.layers { layer(c) }
                c.restoreGState()
                NSGraphicsContext.current = NSGraphicsContext(cgContext: c, flipped: true)
                words.draw(at: NSPoint(x: left + art + gap, y: -b.height / 2))
                NSGraphicsContext.current = nil
            }
        }
        print(icon.layers.count)
    }
}
