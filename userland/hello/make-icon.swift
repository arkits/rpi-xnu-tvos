// make-icon.swift OUTDIR: draws HelloTV's icon layers (back: a gradient, front: "Hi") and its Top Shelf images as PNGs.
import AppKit

func png(_ path: String, _ w: Int, _ h: Int, _ draw: (CGContext, CGFloat, CGFloat) -> Void) {
    let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: w, pixelsHigh: h, bitsPerSample: 8,
                               samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB,
                               bytesPerRow: 0, bitsPerPixel: 0)!
    NSGraphicsContext.saveGraphicsState()
    NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)
    draw(NSGraphicsContext.current!.cgContext, CGFloat(w), CGFloat(h))
    NSGraphicsContext.restoreGraphicsState()
    try! rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: path))
}

func back(_ c: CGContext, _ w: CGFloat, _ h: CGFloat) {
    let colors = [NSColor(red: 0.10, green: 0.45, blue: 0.95, alpha: 1).cgColor,
                  NSColor(red: 0.45, green: 0.15, blue: 0.75, alpha: 1).cgColor] as CFArray
    let g = CGGradient(colorsSpace: CGColorSpaceCreateDeviceRGB(), colors: colors, locations: [0, 1])!
    c.drawLinearGradient(g, start: CGPoint(x: 0, y: h), end: CGPoint(x: w, y: 0), options: [])
}

func text(_ s: String, _ w: CGFloat, _ h: CGFloat, _ size: CGFloat) {
    let attrs: [NSAttributedString.Key: Any] = [.font: NSFont.systemFont(ofSize: size, weight: .heavy),
                                                .foregroundColor: NSColor.white]
    let str = NSAttributedString(string: s, attributes: attrs)
    let b = str.size()
    str.draw(at: NSPoint(x: (w - b.width) / 2, y: (h - b.height) / 2))
}

let out = CommandLine.arguments[1]
for (name, w, h) in [("small", 400, 240), ("small@2x", 800, 480), ("large", 1280, 768)] {
    png("\(out)/back-\(name).png", w, h) { c, w, h in back(c, w, h) }
    png("\(out)/front-\(name).png", w, h) { _, w, h in text("Hi", w, h, h * 0.5) }
}
for (name, w, h) in [("shelf", 1920, 720), ("shelf@2x", 3840, 1440), ("shelfwide", 2320, 720), ("shelfwide@2x", 4640, 1440)] {
    png("\(out)/\(name).png", w, h) { c, w, h in back(c, w, h); text("Hello, world", w, h, h * 0.25) }
}
