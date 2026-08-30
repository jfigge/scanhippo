#!/usr/bin/env python3
"""Generate a 4-sheet A3 schematic for the CAN Window Decoder."""

W, H = 1680, 1188
LBL = 'font-family="Helvetica Neue,Helvetica,Arial,sans-serif"'
MON = 'font-family="Menlo,Courier New,monospace"'
CANH, CANL = "#8A5D08", "#0F5C44"
LW = 1.7          # standard wire weight
CW = 1.9          # component outline weight

# ---------------------------------------------------------------- primitives
def t(x, y, s, size=12, a="start", f=LBL, w="normal", fill="#000", ls=None):
    e = f' letter-spacing="{ls}"' if ls else ""
    return (f'<text x="{x}" y="{y}" {f} font-size="{size}" text-anchor="{a}" '
            f'font-weight="{w}" fill="{fill}"{e}>{s}</text>')

def wire(*pts, c="#000", w=LW):
    d = " ".join(f"{x},{y}" for x, y in pts)
    return f'<polyline points="{d}" fill="none" stroke="{c}" stroke-width="{w}" stroke-linecap="round"/>'

def dot(x, y, r=4.2, c="#000"):
    return f'<circle cx="{x}" cy="{y}" r="{r}" fill="{c}"/>'

def box(x, y, w, h, sw=CW, dash=None, fill="none"):
    d = f' stroke-dasharray="{dash}"' if dash else ""
    return (f'<rect x="{x}" y="{y}" width="{w}" height="{h}" fill="{fill}" '
            f'stroke="#000" stroke-width="{sw}"{d}/>')

def gnd(x, y, drop=26):
    """Ground symbol; stem starts at (x,y) going down."""
    b = y + drop
    return (wire((x, y), (x, b))
            + f'<line x1="{x-17}" y1="{b}" x2="{x+17}" y2="{b}" stroke="#000" stroke-width="2.4"/>'
            + f'<line x1="{x-10}" y1="{b+6}" x2="{x+10}" y2="{b+6}" stroke="#000" stroke-width="2.4"/>'
            + f'<line x1="{x-4}"  y1="{b+12}" x2="{x+4}" y2="{b+12}" stroke="#000" stroke-width="2.4"/>')

def pwr(x, y, label="+5V", rise=26):
    """Power flag; stem starts at (x,y) going up."""
    tp = y - rise
    return (wire((x, y), (x, tp))
            + f'<line x1="{x-16}" y1="{tp}" x2="{x+16}" y2="{tp}" stroke="#000" stroke-width="2.4"/>'
            + t(x, tp - 8, label, 12, "middle", MON, "bold"))

def res_h(x, y, ref="", val="", w=48, h=17, oneline=False):
    s = box(x, y - h/2, w, h)
    if oneline:
        s += t(x + w/2, y - h/2 - 9, f"{ref}  {val}".strip(), 12, "middle", MON, "bold")
        return s
    if ref: s += t(x + w/2, y - h/2 - 9, ref, 12.5, "middle", MON, "bold")
    if val: s += t(x + w/2, y + h/2 + 17, val, 12, "middle", MON)
    return s

def vlabel_below(x, y, ref="", val=""):
    """Ref/value stacked below a shunt component's ground symbol."""
    s = t(x, y, ref, 12.5, "middle", MON, "bold")
    if val: s += t(x, y + 16, val, 11.5, "middle", MON)
    return s

def res_v(x, y, ref="", val="", h=48, w=17, side="left"):
    s = box(x - w/2, y, w, h)
    if side == "left":
        s += t(x - w/2 - 11, y + h/2 - 2, ref, 12.5, "end", MON, "bold")
        s += t(x - w/2 - 11, y + h/2 + 14, val, 12, "end", MON)
    else:
        s += t(x + w/2 + 11, y + h/2 - 2, ref, 12.5, "start", MON, "bold")
        s += t(x + w/2 + 11, y + h/2 + 14, val, 12, "start", MON)
    return s

def cap_v(x, y, ref="", val="", gap=11, pw=26):
    """Non-polarised cap, vertical, plates centred at y; pins at y-16 and y+16."""
    s = (wire((x, y - 17), (x, y - gap/2))
         + f'<line x1="{x-pw/2}" y1="{y-gap/2}" x2="{x+pw/2}" y2="{y-gap/2}" stroke="#000" stroke-width="2.6"/>'
         + f'<line x1="{x-pw/2}" y1="{y+gap/2}" x2="{x+pw/2}" y2="{y+gap/2}" stroke="#000" stroke-width="2.6"/>'
         + wire((x, y + gap/2), (x, y + 17)))
    s += t(x + pw/2 + 9, y - 2, ref, 12.5, "start", MON, "bold")
    s += t(x + pw/2 + 9, y + 14, val, 12, "start", MON)
    return s

def cap_pol_v(x, y, ref="", val="", gap=12, pw=28):
    """Polarised (electrolytic) cap, + plate on top."""
    s = (wire((x, y - 18), (x, y - gap/2))
         + f'<line x1="{x-pw/2}" y1="{y-gap/2}" x2="{x+pw/2}" y2="{y-gap/2}" stroke="#000" stroke-width="2.6"/>'
         + f'<path d="M{x-pw/2},{y+gap/2+5} Q{x},{y+gap/2-5} {x+pw/2},{y+gap/2+5}" fill="none" stroke="#000" stroke-width="2.6"/>'
         + wire((x, y + gap/2 + 4), (x, y + 18)))
    s += t(x - pw/2 - 7, y - gap/2 - 4, "+", 14, "end", MON, "bold")
    s += t(x + pw/2 + 9, y - 2, ref, 12.5, "start", MON, "bold")
    s += t(x + pw/2 + 9, y + 14, val, 12, "start", MON)
    return s

def diode_v(x, y, up=True, size=15):
    """Vertical diode, body centred at y. up=True means it conducts upward."""
    if up:
        s = (f'<path d="M{x-size},{y+size*0.9} L{x+size},{y+size*0.9} L{x},{y-size*0.5} Z" '
             f'fill="none" stroke="#000" stroke-width="{CW}"/>'
             f'<line x1="{x-size}" y1="{y-size*0.5}" x2="{x+size}" y2="{y-size*0.5}" stroke="#000" stroke-width="2.6"/>')
    else:
        s = (f'<path d="M{x-size},{y-size*0.9} L{x+size},{y-size*0.9} L{x},{y+size*0.5} Z" '
             f'fill="none" stroke="#000" stroke-width="{CW}"/>'
             f'<line x1="{x-size}" y1="{y+size*0.5}" x2="{x+size}" y2="{y+size*0.5}" stroke="#000" stroke-width="2.6"/>')
    return s

def diode_h(x, y, size=15):
    """Horizontal diode conducting left->right, body centred at x."""
    return (f'<path d="M{x-size*0.9},{y-size} L{x-size*0.9},{y+size} L{x+size*0.5},{y} Z" '
            f'fill="none" stroke="#000" stroke-width="{CW}"/>'
            f'<line x1="{x+size*0.5}" y1="{y-size}" x2="{x+size*0.5}" y2="{y+size}" stroke="#000" stroke-width="2.6"/>')

def tvs_v(x, y, size=14):
    """Bidirectional TVS: two opposed triangles with bent cathode bars."""
    s = (f'<path d="M{x-size},{y-2} L{x+size},{y-2} L{x},{y-size*1.4-2} Z" fill="none" stroke="#000" stroke-width="{CW}"/>'
         f'<path d="M{x-size},{y+2} L{x+size},{y+2} L{x},{y+size*1.4+2} Z" fill="none" stroke="#000" stroke-width="{CW}"/>')
    return s

def zener_v(x, y, size=15):
    """Zener/shunt reference, cathode up."""
    return (f'<path d="M{x-size},{y+size*0.9} L{x+size},{y+size*0.9} L{x},{y-size*0.5} Z" '
            f'fill="none" stroke="#000" stroke-width="{CW}"/>'
            f'<path d="M{x-size-5},{y-size*0.5-6} L{x-size},{y-size*0.5} L{x+size},{y-size*0.5} L{x+size+5},{y-size*0.5+6}" '
            f'fill="none" stroke="#000" stroke-width="2.6"/>')

def amp(x, y, w=74, h=86, ref="", sub="", plus_top=True):
    """Triangle amplifier. Returns (svg, plus_pin, minus_pin, out_pin)."""
    cy = y + h/2
    s = (f'<path d="M{x},{y} L{x},{y+h} L{x+w},{cy} Z" fill="none" stroke="#000" stroke-width="{CW}"/>')
    py, my = (cy - 18, cy + 18) if plus_top else (cy + 18, cy - 18)
    s += t(x + 13, py + 6, "+", 17, "start", LBL, "bold")
    s += t(x + 13, my + 6, "−", 17, "start", LBL, "bold")
    if ref: s += t(x + w/2 - 4, y - 10, ref, 12.5, "middle", MON, "bold")
    if sub: s += t(x + w/2 - 4, y + h + 20, sub, 11.5, "middle", MON)
    return s, (x, py), (x, my), (x + w, cy)

def nand(x, y, n=2, h=52, ref=""):
    """NAND gate. Returns (svg, [input pins], out pin)."""
    r = h/2
    s = (f'<path d="M{x},{y} H{x+22} A{r},{r} 0 0 1 {x+22},{y+h} H{x} Z" '
         f'fill="none" stroke="#000" stroke-width="{CW}"/>'
         f'<circle cx="{x+22+r+5}" cy="{y+r}" r="5" fill="none" stroke="#000" stroke-width="{CW}"/>')
    if ref: s += t(x + 26, y + h + 20, ref, 12, "middle", MON, "bold")
    step = h / (n + 1)
    pins = [(x, y + step * (i + 1)) for i in range(n)]
    return s, pins, (x + 22 + r + 10, y + r)

def inv(x, y, w=44, h=44, ref=""):
    cy = y + h/2
    s = (f'<path d="M{x},{y} L{x},{y+h} L{x+w},{cy} Z" fill="none" stroke="#000" stroke-width="{CW}"/>'
         f'<circle cx="{x+w+5}" cy="{cy}" r="5" fill="none" stroke="#000" stroke-width="{CW}"/>')
    if ref: s += t(x + w/2, y + h + 20, ref, 12, "middle", MON, "bold")
    return s, (x, cy), (x + w + 10, cy)

def netlabel(x, y, name, d="right", color="#000", wl=96):
    """Flag-shaped net label anchored at x. wl is the total span including the
    flag; a stub is only drawn when wl actually clears the flag body, so an
    output label (wire arriving from the left) never draws back through itself."""
    tw = max(len(name) * 8.6 + 26, 62)
    if d == "right":
        p = f"M{x},{y-13} H{x+tw-11} L{x+tw},{y} L{x+tw-11},{y+13} H{x} Z"
        tx, ta = x + 11, "start"
        s = f'<path d="{p}" fill="none" stroke="{color}" stroke-width="{CW}"/>'
        if wl > tw + 2:
            s += wire((x + tw, y), (x + wl, y), c=color)
    else:
        p = f"M{x},{y-13} H{x-tw+11} L{x-tw},{y} L{x-tw+11},{y+13} H{x} Z"
        tx, ta = x - 11, "end"
        s = f'<path d="{p}" fill="none" stroke="{color}" stroke-width="{CW}"/>'
        if wl > tw + 2:
            s += wire((x - tw, y), (x - wl, y), c=color)
    s += t(tx, y + 5, name, 13, ta, MON, "bold", color)
    return s

def nl_width(name):
    return max(len(name) * 8.6 + 26, 62)

def testpoint(x, y, label):
    return (f'<circle cx="{x}" cy="{y}" r="6" fill="none" stroke="#000" stroke-width="{CW}"/>'
            + t(x + 13, y + 5, label, 11.5, "start", MON))

def ic_note(x, y, lines, w=430, title=""):
    """Bordered note block."""
    h = 26 + len(lines) * 20 + (24 if title else 0)
    s = box(x, y, w, h, sw=1.4)
    yy = y + 24
    if title:
        s += t(x + 14, yy, title, 12.5, "start", LBL, "bold", ls="0.09em")
        s += f'<line x1="{x}" y1="{y+34}" x2="{x+w}" y2="{y+34}" stroke="#000" stroke-width="1.4"/>'
        yy = y + 56
    for ln in lines:
        s += t(x + 14, yy, ln, 12, "start", MON)
        yy += 20
    return s

# ---------------------------------------------------------------- sheet frame
def frame(n, subtitle):
    s = box(24, 24, W - 48, H - 48, sw=2.4)
    s += box(30, 30, W - 60, H - 60, sw=1.0)
    # zone letters/numbers along the border
    tb_x, tb_y = W - 30 - 470, H - 30 - 128
    for i, c in enumerate("ABCDEFGH"):
        xx = 30 + (W - 60) * (i + 0.5) / 8
        s += t(xx, 46, c, 11, "middle", MON, fill="#555")
        if xx < tb_x - 8:                       # skip marks under the title block
            s += t(xx, H - 36, c, 11, "middle", MON, fill="#555")
    for i in range(6):
        yy = 30 + (H - 60) * (i + 0.5) / 6
        s += t(44, yy + 4, str(i + 1), 11, "middle", MON, fill="#555")
        if yy < tb_y - 8:
            s += t(W - 44, yy + 4, str(i + 1), 11, "middle", MON, fill="#555")

    # title block, bottom right
    x0, y0, bw, bh = W - 30 - 470, H - 30 - 128, 470, 128
    s += box(x0, y0, bw, bh, sw=2.0)
    s += f'<line x1="{x0}" y1="{y0+42}" x2="{x0+bw}" y2="{y0+42}" stroke="#000" stroke-width="1.4"/>'
    s += f'<line x1="{x0}" y1="{y0+76}" x2="{x0+bw}" y2="{y0+76}" stroke="#000" stroke-width="1.4"/>'
    for dx in (156, 292):
        s += f'<line x1="{x0+dx}" y1="{y0+76}" x2="{x0+dx}" y2="{y0+bh}" stroke="#000" stroke-width="1.4"/>'
    s += t(x0 + 14, y0 + 29, "CAN WINDOW DECODER", 19, "start", LBL, "bold", ls="0.01em")
    s += t(x0 + 14, y0 + 64, subtitle, 12.5, "start", MON)
    cells = [("SHEET", f"{n} OF 4"), ("REV", "A"), ("DATE", "2026-08-27")]
    for i, (lab, val) in enumerate(cells):
        cx = x0 + 14 + (0 if i == 0 else (156 if i == 1 else 292))
        s += t(cx, y0 + 95, lab, 9.5, "start", LBL, fill="#555", ls="0.14em")
        s += t(cx, y0 + 118, val, 14, "start", MON, "bold")
    s += t(x0 + bw - 14, y0 + 64, "ISO 11898-2 bus tap", 11, "end", MON, fill="#555")
    return s

def sheet_title(x, y, text):
    return (t(x, y, text, 17, "start", LBL, "bold", ls="0.05em")
            + f'<line x1="{x}" y1="{y+11}" x2="{x+330}" y2="{y+11}" stroke="#000" stroke-width="2.4"/>')

# ================================================================= SHEET 1
def sheet1():
    s = frame(1, "1 — POWER ENTRY & PRECISION REFERENCE")
    s += sheet_title(70, 84, "A.  BUS POWER ENTRY")

    # --- connector
    s += box(70, 120, 118, 300)
    s += t(129, 148, "J1", 14, "middle", MON, "bold")
    s += t(129, 168, "J1962", 11.5, "middle", MON)
    s += t(129, 184, "OBD-II", 11.5, "middle", MON, fill="#555")
    pins = [(16, "+12V", 224), (4, "CHASSIS", 262), (5, "GND", 300), (6, "CAN-H", 348), (14, "CAN-L", 386)]
    for num, nm, yy in pins:
        s += t(82, yy + 5, str(num), 12, "start", MON, "bold")
        s += t(178, yy + 5, nm, 11.5, "end", MON, fill="#333")
        s += wire((188, yy), (206, yy))
    # CAN lines leave to sheet 2
    s += wire((206, 348), (250, 348), c=CANH)
    s += netlabel(250, 348, "CANH", "right", CANH, wl=40)
    s += wire((206, 386), (250, 386), c=CANL)
    s += netlabel(250, 386, "CANL", "right", CANL, wl=40)
    s += t(300, 368, "→ sheet 2", 11, "start", MON, fill="#555")
    # grounds
    s += wire((206, 262), (240, 262)); s += gnd(240, 262, 12)
    s += t(266, 267, "chassis / shield only", 10.5, "start", MON, fill="#555")
    s += wire((206, 300), (240, 300)); s += gnd(240, 300, 12)
    s += t(266, 300, "signal ground —", 10.5, "start", MON, fill="#555")
    s += t(266, 314, "board reference", 10.5, "start", MON, fill="#555")

    # --- 12 V chain
    y = 224
    s += wire((206, y), (236, y))
    s += res_h(236, y, "F1", "500mA", w=54); s += t(263, y + 34, "PTC", 10.5, "middle", MON, fill="#555")
    s += wire((290, y), (330, y))
    s += diode_h(345, y); s += t(345, y - 30, "D1", 12.5, "middle", MON, "bold")
    s += t(345, y + 38, "SS34", 11.5, "middle", MON)
    s += wire((360, y), (570, y))
    # TVS1 shunt
    s += dot(404, y)
    s += tvs_v(404, y + 52)
    s += wire((404, y), (404, y + 34)); s += wire((404, y + 74), (404, y + 88))
    s += gnd(404, y + 88, 16)
    s += vlabel_below(404, y + 148, "TVS1", "SMBJ26A")
    # C1 bulk
    s += dot(478, y)
    s += cap_pol_v(478, y + 60, "", ""); s += wire((478, y), (478, y + 42))
    s += wire((478, y + 78), (478, y + 92)); s += gnd(478, y + 92, 16)
    s += vlabel_below(478, y + 188, "C1", "100µF 50V")
    # C2 LDO input
    s += dot(534, y)
    s += cap_v(534, y + 58, "", ""); s += wire((534, y), (534, y + 41))
    s += wire((534, y + 75), (534, y + 90)); s += gnd(534, y + 90, 16)
    s += vlabel_below(534, y + 148, "C2", "100nF")

    # --- LDO
    s += box(570, 190, 156, 92)
    s += t(648, 216, "U1", 14, "middle", MON, "bold")
    s += t(648, 238, "TLE4275G", 12, "middle", MON)
    s += t(648, 256, "5V LDO", 11, "middle", MON, fill="#555")
    s += t(582, 228, "IN", 11, "start", MON, fill="#555")
    s += t(714, 228, "OUT", 11, "end", MON, fill="#555")
    s += t(648, 276, "GND", 10.5, "middle", MON, fill="#555")
    s += wire((726, y), (858, y))
    s += wire((648, 282), (648, 306)); s += gnd(648, 306, 14)
    # C3 LDO output
    s += dot(792, y)
    s += cap_v(792, y + 58, "", ""); s += wire((792, y), (792, y + 41))
    s += wire((792, y + 75), (792, y + 90)); s += gnd(792, y + 90, 16)
    s += vlabel_below(792, y + 148, "C3", "10µF")
    s += dot(858, y); s += pwr(858, y, "+5V", 34)
    s += t(858, y + 34, "→ all ICs", 11.5, "middle", MON, fill="#333")

    # --- precision reference option
    s += box(940, 120, 690, 320, sw=1.4, dash="7 6")
    s += t(958, 148, "OPTIONAL PRECISION REFERENCE", 12.5, "start", LBL, "bold", ls="0.05em")
    s += t(958, 170, "Fit in place of the +5V feed to R1. Removes the regulator's ±2%",
           11.5, "start", MON, fill="#444")
    s += t(958, 188, "tolerance: worst-case error at the 3.30V tap falls ±103 → ±37 mV.",
           11.5, "start", MON, fill="#444")
    yr = 292
    s += wire((1010, yr), (1010, yr - 26)); s += pwr(1010, yr - 26, "+12V", 22)
    s += t(1010, yr - 74, "from D1 cathode", 11, "middle", MON, fill="#555")
    s += wire((1010, yr), (1090, yr))
    s += res_h(1090, yr, "R0", "5.11k 1% ½W", w=54)
    s += wire((1144, yr), (1224, yr)); s += dot(1224, yr)
    s += wire((1224, yr), (1224, yr + 30))
    s += zener_v(1224, yr + 52)
    s += wire((1224, yr + 68), (1224, yr + 84)); s += gnd(1224, yr + 84, 16)
    s += t(1250, yr + 46, "D2", 12.5, "start", MON, "bold")
    s += t(1250, yr + 62, "LM4040DIZ-5.0", 11.5, "start", MON)
    s += wire((1224, yr), (1400, yr))
    s += netlabel(1400, yr, "VREF 5.000V", "right", wl=0)
    s += t(958, yr + 124, "At 6 V cold crank: 161 µA total − 100.5 µA ladder = 61 µA through",
           11, "start", MON, fill="#555")
    s += t(958, yr + 142, "D2 (min 60 µA). At 16 V: 2.15 mA, D2 dissipates 10 mW.",
           11, "start", MON, fill="#555")

    # ================= B. reference ladder
    s += sheet_title(70, 492, "B.  PRECISION REFERENCE LADDER")
    lx = 250
    ytop = 566
    s += pwr(lx, ytop, "+5V / VREF", 30)
    s += wire((lx, ytop), (lx, ytop + 20))
    rows = [("R1", "16.9k", "3.302 V", "VT_330", "H_HI · L_HI"),
            ("R2", "5.49k", "2.750 V", "VT_275", "H_UW · L_UW"),
            ("R3", "2.49k", "2.500 V", None,     "midpoint monitor"),
            ("R4", "2.49k", "2.250 V", "VT_225", "H_LW · L_LW"),
            ("R5", "5.49k", "1.698 V", "VT_170", "H_LO · L_LO"),
            ("R6", "16.9k", None,      None,     None)]
    yy = ytop + 20
    taps = []
    for ref, val, volt, net, use in rows:
        s += res_v(lx, yy, ref, val + " 0.1%", h=46)
        yy += 46
        if volt:
            s += wire((lx, yy), (lx, yy + 36))
            s += dot(lx, yy + 18)
            s += wire((lx, yy + 18), (lx + 84, yy + 18))
            taps.append((yy + 18, volt, net, use))
            yy += 36
    s += wire((lx, yy), (lx, yy + 22)); s += gnd(lx, yy + 22, 12)
    s += t(lx, yy + 70, "chain 100.5 µA", 11, "middle", MON, fill="#555")

    # buffers
    bx = 596
    cpx = lx + 220                                   # tap decoupling, clear of the labels
    for i, (ty, volt, net, use) in enumerate(taps):
        s += t(lx + 92, ty - 6, volt, 13, "start", MON, "bold")
        s += t(lx + 92, ty + 12, use, 11, "start", MON, fill="#555")
        if net is None:
            s += wire((lx + 84, ty), (bx + 30, ty))
            s += testpoint(bx + 36, ty, "TP1 — monitor only, not buffered")
            continue
        s += wire((lx + 84, ty), (bx, ty))
        a, pp, mp, op = amp(bx, ty - 26, w=58, h=52, ref="", sub="")
        s += a
        s += t(bx - 8, ty - 13, f"U2{'ABCD'[i if i < 2 else i-1]}", 12.5, "end", MON, "bold")
        s += wire((bx, ty), (bx, pp[1]))          # into + pin
        s += wire((op[0], op[1]), (op[0] + 24, op[1]))
        s += wire((op[0] + 24, op[1]), (op[0] + 24, op[1] + 30), (bx - 13, op[1] + 30),
                  (bx - 13, mp[1]), (bx, mp[1]))
        s += dot(op[0] + 24, op[1])
        s += netlabel(op[0] + 44, op[1], net, "right", wl=0)
        s += dot(cpx, ty)
        s += wire((cpx, ty), (cpx, ty + 30))
        s += cap_v(cpx, ty + 47, "", "", pw=22)
        s += wire((cpx, ty + 64), (cpx, ty + 74)); s += gnd(cpx, ty + 74, 10)
    s += t(cpx, taps[0][0] - 24, "C5–C9  100nF", 11, "middle", MON, fill="#555")

    s += t(bx - 30, 1070, "U2 = MCP6004 quad, DC buffers. Their low output impedance stops the two",
           11.5, "start", MON, fill="#444")
    s += t(bx - 30, 1088, "cells sharing each tap from modulating one another's trip point.",
           11.5, "start", MON, fill="#444")

    s += ic_note(940, 540, [
        "Tap        Target     Actual      Error",
        "VT_330     3.300 V    3.3018 V    +1.8 mV",
        "VT_275     2.750 V    2.7502 V    +0.2 mV",
        "TP1        2.500 V    2.5000 V     0.0 mV",
        "VT_225     2.250 V    2.2498 V    -0.2 mV",
        "VT_170     1.700 V    1.6982 V    -1.8 mV",
        "",
        "Chain total 49.76 k, all E96 stock values,",
        "no trimming required.",
    ], w=430, title="LADDER VERIFICATION")

    s += ic_note(940, 800, [
        "R1..R6 must be 0.1% 25ppm. 1% parts give",
        "up to ±60 mV of tap error and will eat the",
        "200 mV of margin the 3.30 V threshold has.",
        "",
        "Star the ladder ground back to the U1 GND",
        "pin. Do not share the return path that",
        "carries 74HC switching current.",
    ], w=430, title="CRITICAL")
    return s

# ================================================================= SHEET 2
def sheet2():
    s = frame(2, "2 — CAN FRONT END & COMPARATOR ARRAY")
    s += sheet_title(70, 84, "C.  BUS FRONT END  (×2, one per line)")

    for ch, (x0, name, out, col, rref, dref, cref, uref) in enumerate([
            (100, "CANH", "CANH_B", CANH, "R7", "D3", "C10", "U3A"),
            (860, "CANL", "CANL_B", CANL, "R8", "D4", "C11", "U3B")]):
        ysig = 176
        nl_w = nl_width(name)
        s += netlabel(x0, ysig, name, "right", col, wl=nl_w + 40)
        s += dot(x0 + nl_w + 40, ysig)
        # TVS to ground
        s += wire((x0 + nl_w + 40, ysig), (x0 + nl_w + 40, ysig + 44))
        s += tvs_v(x0 + nl_w + 40, ysig + 66)
        s += wire((x0 + nl_w + 40, ysig + 88), (x0 + nl_w + 40, ysig + 100))
        s += gnd(x0 + nl_w + 40, ysig + 100, 14)
        s += vlabel_below(x0 + nl_w + 40, ysig + 148, "TVS2" if ch == 0 else "", "NUP2105L" if ch == 0 else "")

        # series R
        rx = x0 + 300
        s += wire((x0 + nl_w + 40, ysig), (rx, ysig))
        s += res_h(rx, ysig, rref, "4.7k 1%", w=52)
        s += t(rx + 26, ysig + 40, "2.2k @ 1 Mbit/s", 10.5, "middle", MON, fill="#555")
        # clamp node
        nx = rx + 110
        s += wire((rx + 52, ysig), (nx + 130, ysig))
        s += dot(nx, ysig)
        s += wire((nx, ysig), (nx, ysig - 44)); s += diode_v(nx, ysig - 66, up=True)
        s += wire((nx, ysig - 88), (nx, ysig - 96)); s += pwr(nx, ysig - 96, "+5V", 22)
        s += wire((nx, ysig), (nx, ysig + 44)); s += diode_v(nx, ysig + 66, up=True)
        s += wire((nx, ysig + 88), (nx, ysig + 100)); s += gnd(nx, ysig + 100, 14)
        s += t(nx + 22, ysig - 62, dref, 12.5, "start", MON, "bold")
        s += t(nx + 22, ysig - 46, "BAV99", 11.5, "start", MON)
        # cap
        cx = nx + 74
        s += dot(cx, ysig)
        s += cap_v(cx, ysig + 60, "", "", pw=22); s += wire((cx, ysig), (cx, ysig + 43))
        s += wire((cx, ysig + 77), (cx, ysig + 90)); s += gnd(cx, ysig + 90, 14)
        s += vlabel_below(cx, ysig + 148, cref, "10pF")
        # buffer
        ax = nx + 130
        a, pp, mp, op = amp(ax, ysig - 18, w=72, h=84, ref=uref, sub="OPA2365")
        s += a
        s += wire((ax, ysig), (ax, pp[1]))
        s += wire(op, (op[0] + 30, op[1]))
        s += wire((op[0] + 30, op[1]), (op[0] + 30, op[1] + 60), (ax - 16, op[1] + 60),
                  (ax - 16, mp[1]), (ax, mp[1]))
        s += dot(op[0] + 30, op[1])
        s += netlabel(op[0] + 50, op[1], out, "right", col, wl=0)
        s += t(op[0] + 50, op[1] + 34, "→ 4 cells below", 10.5, "start", MON, fill="#555")

    s += t(100, 364, "TVS2 is one dual package serving both lines. Series R limits a −27 V…+40 V bus fault to ≈ 7 mA; BAV99 leakage ≈1 nA → ≈5 µV error, where a Schottky would cost millivolts.",
           11.5, "start", MON, fill="#444")

    # ---------------- comparator array
    s += sheet_title(70, 396, "D.  COMPARATOR ARRAY  (8 cells)")
    s += t(430, 396, "Rule: the 10k isolation resistor always sits in the (+) path; the 1M feedback always returns to that same pin.",
           11.5, "start", MON, fill="#444")

    cells = [
        ("U4A", "CANH_B", "VT_330", "H_HI", True,  "R9",  "R17", CANH),
        ("U4B", "CANH_B", "VT_275", "H_UW", False, "R10", "R18", CANH),
        ("U4C", "CANH_B", "VT_225", "H_LW", True,  "R11", "R19", CANH),
        ("U4D", "CANH_B", "VT_170", "H_LO", False, "R12", "R20", CANH),
        ("U5A", "CANL_B", "VT_330", "L_HI", True,  "R13", "R21", CANL),
        ("U5B", "CANL_B", "VT_275", "L_UW", False, "R14", "R22", CANL),
        ("U5C", "CANL_B", "VT_225", "L_LW", True,  "R15", "R23", CANL),
        ("U5D", "CANL_B", "VT_170", "L_LO", False, "R16", "R24", CANL),
    ]
    s += t(70, 428, "U4, U5 = MCP6564 quad, 60 ns push-pull", 11.5, "start", MON, fill="#444")
    for i, (ref, sig, thr, out, sig_plus, riso, rf, col) in enumerate(cells):
        cxx = 100 + (i // 4) * 790
        cyy = 436 + (i % 4) * 148
        cy = cyy + 78
        py, my = cy - 18, cy + 18
        plus_net, plus_col = (sig, col) if sig_plus else (thr, "#000")
        minus_net, minus_col = (thr, "#000") if sig_plus else (sig, col)
        # plus path with R_iso
        s += netlabel(cxx, py, plus_net, "right", plus_col, wl=70)
        s += res_h(cxx + 150, py, riso, "10k", w=48)
        s += wire((cxx + 198, py), (cxx + 300, py))
        s += dot(cxx + 250, py)
        # minus path
        s += netlabel(cxx, my, minus_net, "right", minus_col, wl=70)
        s += wire((cxx + 150, my), (cxx + 300, my))
        # comparator
        a, pp, mp, op = amp(cxx + 300, cy - 42, w=72, h=84, ref=ref, sub="")
        s += a
        # feedback — label on one line above the resistor, clear of the ref designator
        s += wire((cxx + 420, cy), (cxx + 420, cy - 76), (cxx + 250, cy - 76), (cxx + 250, py))
        s += res_h(cxx + 306, cy - 76, rf, "1M", w=48, oneline=True)
        s += dot(cxx + 420, cy)
        s += wire(op, (cxx + 470, cy))
        s += netlabel(cxx + 470, cy, out, "right", wl=0)
        s += t(cxx + 560, cy + 5, "→ sheet 3", 10.5, "start", MON, fill="#666")
    return s

# ================================================================= SHEET 3
def sheet3():
    s = frame(3, "3 — DECODE LOGIC & OUTPUTS")
    s += sheet_title(70, 84, "E.  STATE DECODE")

    ins4 = ["H_UW", "H_LW", "L_UW", "L_LW"]
    g1, p1, o1 = nand(420, 140, 4, 96, "U6A  74HC20")
    for i, nm in enumerate(ins4):
        s += netlabel(150, p1[i][1], nm, "right", wl=190)
        s += wire((340, p1[i][1]), p1[i])
    s += g1
    s += wire(o1, (o1[0] + 60, o1[1]))
    s += t(o1[0] + 20, o1[1] - 14, "REC", 13, "start", MON, "bold")
    s += f'<line x1="{o1[0]+20}" y1="{o1[1]-27}" x2="{o1[0]+57}" y2="{o1[1]-27}" stroke="#000" stroke-width="1.8"/>'
    s += t(150, 128, "recessive: both lines inside the 2.25–2.75 V window", 11.5, "start", MON, fill="#555")

    g2, p2, o2 = nand(420, 330, 2, 60, "U7A  74HC00")
    for i, nm in enumerate(["H_HI", "L_LO"]):
        s += netlabel(150, p2[i][1], nm, "right", wl=190)
        s += wire((340, p2[i][1]), p2[i])
    s += g2
    s += wire(o2, (o2[0] + 60, o2[1]))
    s += t(o2[0] + 20, o2[1] - 14, "DOM", 13, "start", MON, "bold")
    s += f'<line x1="{o2[0]+20}" y1="{o2[1]-27}" x2="{o2[0]+64}" y2="{o2[1]-27}" stroke="#000" stroke-width="1.8"/>'
    s += t(150, 318, "dominant: H above 3.30 V and L below 1.70 V", 11.5, "start", MON, fill="#555")

    g3, p3, o3 = nand(420, 486, 2, 60, "U7D  74HC00")
    for i, nm in enumerate(["H_LO", "L_HI"]):
        s += netlabel(150, p3[i][1], nm, "right", wl=190)
        s += wire((340, p3[i][1]), p3[i])
    s += g3
    s += t(o3[0] + 20, o3[1] - 14, "ERR", 13, "start", MON, "bold")
    s += f'<line x1="{o3[0]+20}" y1="{o3[1]-27}" x2="{o3[0]+58}" y2="{o3[1]-27}" stroke="#000" stroke-width="1.8"/>'
    s += t(150, 474, "crossed: H below 1.70 V and L above 3.30 V", 11.5, "start", MON, fill="#555")

    # ---- SR latch
    s += sheet_title(700, 84, "F.  BIT LATCH & OUTPUTS")
    s += box(760, 250, 300, 250, sw=1.3, dash="7 6")
    s += t(910, 240, "SR LATCH", 12, "middle", LBL, "bold", ls="0.1em")
    g4, p4, o4 = nand(800, 280, 2, 60, "U7B")
    g5, p5, o5 = nand(800, 410, 2, 60, "U7C")
    s += g4 + g5
    # DOM# into U7B upper input
    s += wire((o2[0] + 60, o2[1]), (640, o2[1]), (640, p4[0][1]), p4[0])
    # REC# into U7C lower input
    s += wire((o1[0] + 60, o1[1]), (700, o1[1]), (700, p5[0][1]), p5[0])
    # cross-couple
    s += wire(o4, (o4[0] + 40, o4[1]), (o4[0] + 40, 530), (770, 530), (770, p5[1][1]), p5[1])
    s += wire(o5, (o5[0] + 62, o5[1]), (o5[0] + 62, 262), (782, 262), (782, p4[1][1]), p4[1])
    s += dot(o4[0] + 40, o4[1]); s += dot(o5[0] + 62, o5[1])
    # outputs
    s += wire((o4[0] + 40, o4[1]), (1180, o4[1]))
    s += netlabel(1180, o4[1], "DATA", "right", wl=20)
    s += t(1180, o4[1] - 24, "1 = dominant  (as specified)", 11, "start", MON, fill="#555")
    s += wire((o5[0] + 62, o5[1]), (1180, o5[1]))
    s += netlabel(1180, o5[1], "RXD", "right", wl=20)
    s += t(1180, o5[1] + 30, "inverse — standard CAN polarity,", 11, "start", MON, fill="#555")
    s += t(1180, o5[1] + 46, "drives an MCU CAN RX pin directly", 11, "start", MON, fill="#555")

    # ERROR inverter
    i1, ip, io = inv(800, 570, ref="U8A  74HC04")
    s += i1
    s += wire((o3[0], o3[1]), (700, o3[1]), (700, ip[1]), ip)
    s += wire(io, (1180, io[1]))
    s += netlabel(1180, io[1], "ERROR", "right", wl=20)
    s += t(1180, io[1] - 24, "high = lines crossed", 11, "start", MON, fill="#555")

    # VALID gate
    g6, p6, o6 = nand(800, 680, 4, 96, "U6B  74HC20")
    s += g6
    s += wire((o1[0] + 60, o1[1]), (660, o1[1]), (660, p6[0][1]), p6[0]); s += dot(660, o1[1])
    s += wire((640, o2[1]), (640, p6[1][1]), p6[1]); s += dot(640, o2[1])
    s += wire((700, o3[1]), (700, p6[2][1]), p6[2]); s += dot(700, o3[1])
    s += wire((718, p6[3][1]), p6[3]); s += pwr(718, p6[3][1], "+5V", 22)
    s += wire(o6, (1180, o6[1]))
    s += netlabel(1180, o6[1], "VALID", "right", wl=20)
    s += t(1180, o6[1] + 30, "low = state unresolved. The only warning", 11, "start", MON, fill="#555")
    s += t(1180, o6[1] + 46, "that DATA is stale rather than latched.", 11, "start", MON, fill="#555")

    # ---- output header
    s += sheet_title(70, 660, "G.  OUTPUT HEADER")
    s += box(120, 700, 240, 300)
    s += t(240, 728, "J2", 14, "middle", MON, "bold")
    s += t(240, 748, "2×7  0.1 in", 11.5, "middle", MON, fill="#555")
    hdr = [("1", "DATA"), ("2", "GND"), ("3", "RXD"), ("4", "ERROR"), ("5", "VALID"),
           ("6", "+5V"), ("7", "H_HI"), ("8", "L_HI"), ("9", "H_UW"), ("10", "L_UW"),
           ("11", "H_LW"), ("12", "L_LW"), ("13", "H_LO"), ("14", "L_LO")]
    for i, (pn, nm) in enumerate(hdr):
        yy = 776 + i * 16
        s += t(136, yy, pn, 10.5, "start", MON, fill="#666")
        s += t(168, yy, nm, 11, "start", MON)
    s += t(120, 1024, "Pins 7–14 bring out the raw comparator", 11, "start", MON, fill="#555")
    s += t(120, 1040, "bits — when the decoder misbehaves,", 11, "start", MON, fill="#555")
    s += t(120, 1056, "these say which threshold is at fault.", 11, "start", MON, fill="#555")

    s += ic_note(420, 812, [
        "U1  TLE4275G      5 V LDO",
        "U2  MCP6004       tap buffers      100nF",
        "U3  OPA2365       CAN buffers      100nF",
        "U4  MCP6564       comparators A    100nF",
        "U5  MCP6564       comparators B    100nF",
        "U6  74HC20        REC / VALID      100nF",
        "U7  74HC00        DOM / ERR / latch 100nF",
        "U8  74HC04        ERROR inverter   100nF",
        "",
        "One 100nF X7R at every VDD pin, placed at",
        "the pin, over a solid ground plane.",
    ], w=440, title="DECOUPLING  (C12–C17)")
    return s

# ================================================================= SHEET 4
def sheet4_html():
    bom = [
        ("J1", "Connector", "J1962 OBD-II male", "Pins 4, 5, 6, 14, 16"),
        ("F1", "PTC fuse", "MF-MSMF050", "500 mA hold, resettable"),
        ("D1", "Schottky", "SS34", "Reverse-polarity block, 40 V 3 A"),
        ("TVS1", "TVS diode", "SMBJ26A", "12 V rail transient clamp"),
        ("TVS2", "CAN TVS", "NUP2105L", "Dual 24 V bidirectional, both lines"),
        ("U1", "LDO regulator", "TLE4275G / NCV8664ST50T3G", "5 V, 45 V load dump, ceramic-stable"),
        ("C1", "Electrolytic", "100 µF 50 V", "Bulk"),
        ("C2, C3", "Ceramic", "100 nF / 10 µF X7R", "LDO input and output"),
        ("D2", "Shunt reference", "LM4040DIZ-5.0", "Optional precision ladder supply"),
        ("R0", "Resistor", "5.11 kΩ 1 % ½ W", "Reference bias from 12 V"),
        ("R1, R6", "Resistor", "16.9 kΩ 0.1 % 25 ppm", "Ladder end sections"),
        ("R2, R5", "Resistor", "5.49 kΩ 0.1 % 25 ppm", "Ladder"),
        ("R3, R4", "Resistor", "2.49 kΩ 0.1 % 25 ppm", "Ladder centre, splits at 2.500 V"),
        ("C5–C9", "Ceramic", "100 nF X7R", "One per ladder tap"),
        ("U2", "Quad op-amp", "MCP6004", "Threshold tap buffers, DC only"),
        ("R7, R8", "Resistor", "4.7 kΩ 1 %", "CAN series limiters (2.2 kΩ @ 1 Mbit/s)"),
        ("D3, D4", "Dual diode", "BAV99", "Rail clamps, low leakage"),
        ("C10, C11", "Ceramic", "10 pF C0G", "Input node filter"),
        ("U3", "Dual op-amp", "OPA2365", "CAN-H / CAN-L buffers, 50 MHz RRIO"),
        ("U4, U5", "Quad comparator", "MCP6564", "60 ns, push-pull"),
        ("R9–R16", "Resistor", "10 kΩ 1 %", "Hysteresis isolation"),
        ("R17–R24", "Resistor", "1 MΩ 1 %", "Hysteresis feedback, ≈ 50 mV"),
        ("U6", "Logic", "74HC20", "Dual 4-input NAND — REC and VALID"),
        ("U7", "Logic", "74HC00", "Quad 2-input NAND — DOM, ERR, SR latch"),
        ("U8", "Logic", "74HC04", "Hex inverter — ERROR"),
        ("C12–C17", "Ceramic", "100 nF X7R", "One per IC, at the pin"),
        ("J2", "Header", "2 × 7, 0.1 in", "Outputs plus 8 raw comparator taps"),
    ]
    rows = "".join(
        f'<tr><td class="r">{a}</td><td>{b}</td><td class="v">{c}</td><td class="n">{d}</td></tr>'
        for a, b, c, d in bom)

    truth = [
        ("Idle / recessive", "2.50", "2.50", "1", "0", "0", "1", "0"),
        ("Dominant, typical", "3.50", "1.50", "0", "1", "0", "1", "1"),
        ("Lines crossed", "1.50", "3.50", "0", "0", "1", "1", "hold"),
        ("Weak dominant (ISO min)", "3.25", "1.75", "0", "0", "0", "0", "hold"),
        ("CAN-H shorted to GND", "0.00", "2.50", "0", "0", "0", "0", "hold"),
        ("Bus unpowered", "0.00", "0.00", "0", "0", "0", "0", "hold"),
    ]
    trows = ""
    for i, (nm, h, l, rec, dom, err, val, dat) in enumerate(truth):
        cls = ' class="flag"' if i >= 3 else ""
        trows += (f'<tr{cls}><td class="n">{nm}</td><td class="v">{h}</td><td class="v">{l}</td>'
                  f'<td class="v">{rec}</td><td class="v">{dom}</td><td class="v">{err}</td>'
                  f'<td class="v">{val}</td><td class="v">{dat}</td></tr>')

    return f"""
<div class="sheet s4">
  <div class="frame">
    <h1>BILL OF MATERIALS &amp; BUILD NOTES</h1>
    <div class="cols">
      <div>
        <h2>Bill of materials</h2>
        <table class="bom">
          <thead><tr><th>Ref</th><th>Part</th><th>Value / MPN</th><th>Notes</th></tr></thead>
          <tbody>{rows}</tbody>
        </table>
      </div>
      <div>
        <h2>Decode behaviour</h2>
        <table class="tt">
          <thead><tr><th>Bus condition</th><th>CAN-H</th><th>CAN-L</th><th>REC</th><th>DOM</th><th>ERR</th><th>VALID</th><th>DATA</th></tr></thead>
          <tbody>{trows}</tbody>
        </table>
        <p class="cap">Shaded rows are states the circuit cannot resolve. All three share
        <b>VALID = 0</b>, which is the only thing distinguishing a stale DATA bit from a latched one.</p>

        <h2>Build notes</h2>
        <ol>
          <li><b>Keep the tap stub under 25 mm.</b> Everything from J1 to R7/R8 is an
              unterminated stub on a transmission line. Route CAN-H and CAN-L as a pair.</li>
          <li><b>Star the ladder ground</b> to the U1 GND pin. Sharing the return that carries
              74HC switching current puts ground bounce straight into your thresholds.</li>
          <li><b>Do not fit 120 Ω termination</b> unless this board physically replaces an
              end-of-bus node. A third terminator degrades signalling for every node.</li>
          <li><b>R17–R24 are optional.</b> They give ≈50 mV of hysteresis and shift each trip
              point by 25 mV. Leave unpopulated on a bench build; fit them on a vehicle.</li>
          <li><b>3.3 V microcontroller:</b> substitute MCP6569 (open-drain) for U4/U5, pull up to
              3.3 V through 1 kΩ, and use 74LVC logic. Comparators keep their 5 V analogue supply.</li>
        </ol>

        <h2 style="margin-top:6mm">Bring-up sequence</h2>
        <table class="tt bring">
          <thead><tr><th>Step</th><th>Condition</th><th>Measure</th><th>Expect</th></tr></thead>
          <tbody>
            <tr><td class="v">1</td><td class="n">12 V applied, no bus</td><td class="n">U1 pin OUT</td><td class="v">5.00 V ±0.10</td></tr>
            <tr><td class="v">2</td><td class="n">same</td><td class="n">TP1</td><td class="v">2.500 V ±5 mV</td></tr>
            <tr><td class="v">3</td><td class="n">same</td><td class="n">U2 outputs</td><td class="v">3.302 / 2.750 / 2.250 / 1.698</td></tr>
            <tr><td class="v">4</td><td class="n">same</td><td class="n">supply current</td><td class="v">≈ 13 mA</td></tr>
            <tr><td class="v">5</td><td class="n">bus connected, idle</td><td class="n">CANH_B, CANL_B</td><td class="v">≈ 2.5 V both</td></tr>
            <tr><td class="v">6</td><td class="n">bus idle</td><td class="n">J2 pins 9–12</td><td class="v">H_UW H_LW L_UW L_LW = 1</td></tr>
            <tr><td class="v">7</td><td class="n">bus idle</td><td class="n">DATA / VALID</td><td class="v">0 / 1</td></tr>
            <tr><td class="v">8</td><td class="n">bus carrying traffic</td><td class="n">DATA, RXD</td><td class="v">toggling, VALID stays 1</td></tr>
            <tr><td class="v">9</td><td class="n">CAN-H/L deliberately swapped</td><td class="n">ERROR</td><td class="v">high during dominant bits</td></tr>
          </tbody>
        </table>
        <p class="cap">If step 8 shows VALID dropping on traffic, the bus is producing dominants
        weaker than the thresholds — see the margin warning below before assuming a wiring fault.</p>

        <div class="warn">
          <h3>Margin warning — read before ordering</h3>
          <p>The specified 3.30 V / 1.70 V thresholds clear a typical transceiver
          (3.5 V / 1.5 V) by only <b>200 mV</b>. ISO 11898-2 permits a dominant differential as
          low as 1.5 V, which puts the lines at <b>3.25 V / 1.75 V and misses both thresholds</b>
          — a compliant node read as silence.</p>
          <p><b>Fix A:</b> move thresholds to 3.05 V / 1.95 V — a 1.1 V differential trigger.
          Ladder becomes 19.6k / 3.01k / 2.49k / 2.49k / 3.01k / 19.6k (E96, total 50.20 k,
          every tap within ±2.2 mV); nothing else on the board changes.
          <b>Fix B:</b> add a unity-gain difference amplifier ahead of the comparators, referenced
          to the buffered 2.500 V tap. Output is 2.5 + (CAN-H − CAN-L), which maps onto the same
          four taps and the same logic with four comparators instead of eight, and tolerates
          common mode to about +6 V.</p>
        </div>
      </div>
    </div>
    <div class="tb">
      <div class="tb-t">CAN WINDOW DECODER</div>
      <div class="tb-s">4 — BILL OF MATERIALS &amp; BUILD NOTES</div>
      <div class="tb-r">
        <div><span>SHEET</span><b>4 OF 4</b></div>
        <div><span>REV</span><b>A</b></div>
        <div><span>DATE</span><b>2026-08-27</b></div>
      </div>
    </div>
  </div>
</div>"""

# ================================================================= assemble
def svg_sheet(body):
    return (f'<div class="sheet"><svg viewBox="0 0 {W} {H}" width="100%" height="100%" '
            f'xmlns="http://www.w3.org/2000/svg">{body}</svg></div>')

html = f"""<!doctype html><html><head><meta charset="utf-8">
<title>CAN Window Decoder — Schematic</title>
<style>
@page {{ size: 420mm 297mm; margin: 0; }}
* {{ box-sizing: border-box; }}
html, body {{ margin: 0; padding: 0; background: #fff; }}
.sheet {{ width: 420mm; height: 297mm; page-break-after: always; overflow: hidden;
         background: #fff; position: relative; }}
.sheet:last-child {{ page-break-after: auto; }}
svg {{ display: block; }}

/* ---- sheet 4 ---- */
.s4 {{ font-family: "Helvetica Neue", Helvetica, Arial, sans-serif; color: #000; }}
.s4 .frame {{ position: absolute; inset: 6mm; border: 2.4px solid #000; padding: 7mm 8mm; }}
.s4 h1 {{ font-size: 17px; letter-spacing: .05em; margin: 0 0 3mm;
          border-bottom: 2.4px solid #000; padding-bottom: 2mm; }}
.s4 h2 {{ font-size: 12.5px; letter-spacing: .09em; text-transform: uppercase;
          margin: 0 0 2.5mm; color: #000; }}
.s4 h3 {{ font-size: 12px; letter-spacing: .06em; text-transform: uppercase; margin: 0 0 2mm; }}
.s4 .cols {{ display: grid; grid-template-columns: 1fr 1fr; gap: 9mm; }}
.s4 table {{ border-collapse: collapse; width: 100%; }}
.s4 th, .s4 td {{ border-bottom: 1px solid #bbb; padding: 2.5px 6px; text-align: left;
                  font-size: 9.6px; vertical-align: top; }}
.s4 thead th {{ border-bottom: 1.6px solid #000; font-size: 8.4px; letter-spacing: .1em;
                text-transform: uppercase; }}
.s4 td.r, .s4 td.v {{ font-family: Menlo, "Courier New", monospace; white-space: nowrap; }}
.s4 td.r {{ font-weight: 700; }}
.s4 td.n {{ color: #333; }}
.s4 .tt td.v {{ text-align: center; }}
.s4 .tt tr.flag td {{ background: #ececec; }}
.s4 .cap {{ font-size: 9.6px; color: #444; margin: 2mm 0 5mm; line-height: 1.45; }}
.s4 ol {{ margin: 0 0 5mm; padding-left: 5mm; }}
.s4 li {{ font-size: 10px; line-height: 1.5; margin-bottom: 1.6mm; }}
.s4 .warn {{ border: 1.8px solid #000; padding: 3mm 4mm; }}
.s4 .warn p {{ font-size: 9.8px; line-height: 1.5; margin: 0 0 2mm; }}
.s4 .warn p:last-child {{ margin-bottom: 0; }}
.s4 .tb {{ position: absolute; right: 0; bottom: 0; width: 124mm; height: 34mm;
           border: 2px solid #000; border-right: 0; border-bottom: 0; background: #fff; }}
.s4 .tb-t {{ font-size: 19px; font-weight: 700; padding: 3mm 4mm 0; }}
.s4 .tb-s {{ font-family: Menlo, "Courier New", monospace; font-size: 12.5px;
             padding: 2mm 4mm 2.5mm; border-bottom: 1.4px solid #000; }}
.s4 .tb-r {{ display: grid; grid-template-columns: 41mm 36mm 1fr; }}
.s4 .tb-r > div {{ padding: 2.5mm 4mm; border-right: 1.4px solid #000; }}
.s4 .tb-r > div:last-child {{ border-right: 0; }}
.s4 .tb-r span {{ display: block; font-size: 8.4px; letter-spacing: .14em; color: #555; }}
.s4 .tb-r b {{ font-family: Menlo, "Courier New", monospace; font-size: 14px; }}
</style></head><body>
{svg_sheet(sheet1())}
{svg_sheet(sheet2())}
{svg_sheet(sheet3())}
{sheet4_html()}
</body></html>"""

open("schematic.html", "w").write(html)
print("wrote schematic.html", len(html), "bytes")
