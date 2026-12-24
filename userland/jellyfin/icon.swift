// A jellyfish with a play sign: not Jellyfin's logo. (See ../common/make-icon.swift)
import CoreGraphics

private let bell: CGPath = {
    let p = CGMutablePath()
    p.move(to: CGPoint(x: -250, y: 60))
    p.addCurve(to: CGPoint(x: 0, y: -270), control1: CGPoint(x: -262, y: -150), control2: CGPoint(x: -140, y: -270))
    p.addCurve(to: CGPoint(x: 250, y: 60), control1: CGPoint(x: 140, y: -270), control2: CGPoint(x: 262, y: -150))
    // the hem: four scallops, from right to left
    for i in 0..<4 {
        let x = 250 - CGFloat(i) * 125
        p.addCurve(to: CGPoint(x: x - 125, y: 60), control1: CGPoint(x: x - 8, y: 122), control2: CGPoint(x: x - 117, y: 122))
    }
    p.closeSubpath()
    return p
}()

let icon = Icon(top: 0x9a5be8, bottom: 0x0b7fd0, glow: 0xf3c9ff, behind: { c in
    for (x, y, r) in [(-430, 150, 34), (-370, 40, 16), (440, -120, 40), (390, 10, 18), (470, 210, 24), (-480, -190, 22)] as [(CGFloat, CGFloat, CGFloat)] {
        c.shape(disc(x, y, r), rgb(0xffffff, 0.13))
    }
}, layers: [
    { c in
        for (x, long, way) in [(-168, 190, 1), (-58, 262, -1), (58, 262, 1), (168, 190, -1)] as [(CGFloat, CGFloat, CGFloat)] {
            let p = CGMutablePath()
            p.move(to: CGPoint(x: x, y: 40))
            p.addCurve(to: CGPoint(x: x, y: 40 + long), control1: CGPoint(x: x + way * 62, y: 40 + long * 0.42),
                       control2: CGPoint(x: x - way * 62, y: 40 + long * 0.62))
            c.line(p, 36, rgb(0xffffff, 0.95), rgb(0xd6ecff, 0.55))
        }
    },
    { c in c.shape(bell, rgb(0xffffff), rgb(0xe2d2ff), shadow: 0.26) },
    { c in c.shape(polygon([(-62, -168), (112, -72), (-62, 24)], 24), rgb(0xa765ee), rgb(0x3f7fe0)) },
])
