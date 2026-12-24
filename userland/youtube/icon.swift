// A television with a play sign: not YouTube's logo, which is theirs. (See ../common/make-icon.swift)
import CoreGraphics

let icon = Icon(top: 0xff5a4f, bottom: 0xb80f1f, layers: [
    { c in
        let aerial = CGMutablePath()
        aerial.addLines(between: [CGPoint(x: -120, y: -286), CGPoint(x: 0, y: -170), CGPoint(x: 120, y: -286)])
        c.line(aerial, 28, rgb(0xffffff), rgb(0xffd9d5))
        for s in [-1, 1] as [CGFloat] { c.shape(box(s * 150, 262, 100, 60, 26), rgb(0xffd9d5), rgb(0xf2b5b0)) }
    },
    { c in
        c.shape(box(0, 40, 640, 430, 92), rgb(0xffffff), rgb(0xffe4e1), shadow: 0.32)
        c.shape(box(0, 40, 540, 330, 50), rgb(0x5c0a16), rgb(0x2b040b))
    },
    { c in c.shape(polygon([(-72, -62), (118, 40), (-72, 142)], 24), rgb(0xffffff), rgb(0xffe0dc), shadow: 0.35) },
])
