#!/usr/bin/env python3
"""合成映像で検出精度を測る。

g++ -std=c++17 -O2 -shared -fPIC src/detect.cpp tests/capi.cpp -o /tmp/libac.so
python3 tests/bench.py /tmp/libac.so [件数] [種]
"""
import ctypes, os, sys, time
import cv2, numpy as np, skimage

W, H = 1920, 1080
D = os.path.join(os.path.dirname(skimage.__file__), 'data')
PH = [cv2.imread(f'{D}/{n}') for n in
      ('coffee.png', 'astronaut.png', 'motorcycle_left.png', 'rocket.jpg', 'chelsea.png', 'hubble_deep_field.jpg')]
lib = ctypes.CDLL(sys.argv[1])
lib.ac_new.restype = ctypes.c_void_p
lib.ac_add.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t]
lib.ac_detect.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int]
lib.ac_free.argtypes = [ctypes.c_void_p]


def detect(frames):
    h, w = frames[0].shape[:2]
    a = lib.ac_new(w, h)
    for f in frames:
        b = np.ascontiguousarray(np.dstack([f, np.full((h, w), 255, np.uint8)]))
        lib.ac_add(a, b.ctypes.data, w * 4)
    out = np.zeros((16, 6), np.int32)
    n = lib.ac_detect(a, out.ctypes.data, 16)
    lib.ac_free(a)
    return n < 0, out[:abs(n)].tolist()


def game(rng, kind, w, h, n):
    """w x h の低解像度ゲーム画面を n 枚"""
    fr = []
    if kind == 'tiles':  # 横スクロール
        lw = w * 3
        lv = np.zeros((h, lw, 3), np.uint8); lv[:] = rng.integers(60, 230, 3)
        for _ in range(60):
            x, y = rng.integers(0, lw // 16) * 16, rng.integers(h // 32, h // 16) * 16
            lv[y:y + 16, x:x + 16 * rng.integers(1, 6)] = rng.integers(30, 255, 3)
        lv[h - 24:] = rng.integers(40, 160, 3); lv[h - 24:, ::16] = 20
        sp = rng.integers(1, 5)
        for i in range(n):
            f = lv[:, i * sp:i * sp + w].copy()
            x = w // 3; y = int(h * .6 + 20 * np.sin(i / 3)); f[y:y + 24, x:x + 16] = (40, 40, 220)
            cv2.putText(f, f'SCORE {i*10:05d}', (10, 16), 0, .4, (255, 255, 255), 1); fr.append(f)
    elif kind in ('photo', 'dark', 'verydark'):  # 3D 風のカメラ移動
        p = PH[rng.integers(len(PH) - 1)]; s = max((w + 80) / p.shape[1], (h + 60) / p.shape[0])
        p = cv2.resize(p, None, fx=s * 1.05, fy=s * 1.05)
        if kind != 'photo':
            yy, xx = np.mgrid[0:h, 0:w]
            g = np.exp(-(((xx - w / 2) / (w * .38)) ** 2 + ((yy - h / 2) / (h * .4)) ** 2))[..., None]
            g = g * (.55 if kind == 'dark' else .16) + (.06 if kind == 'dark' else .02)
        for i in range(n):
            f = p[i % 50:i % 50 + h, i * 2 % 70:i * 2 % 70 + w]
            fr.append(f.copy() if kind == 'photo' else (f * g).astype(np.uint8))
    elif kind == 'stars':  # 黒背景のシューティング
        st = rng.integers(0, [w, h], (90, 2))
        for i in range(n):
            f = np.zeros((h, w, 3), np.uint8)
            for k, (x, y) in enumerate(st): f[(y + i * (1 + k % 3)) % h, x] = 120 + k
            f[h - 40:h - 24, w // 2:w // 2 + 16] = (200, 120, 60)
            cv2.putText(f, f'1UP {i:04d}', (8, 14), 0, .4, (255, 255, 255), 1); fr.append(f)
    elif kind == 'menu':  # 動かない画面。枠付きの窓あり
        f = np.zeros((h, w, 3), np.uint8); f[:] = rng.integers(20, 120, 3)
        for _ in range(3):
            x, y = rng.integers(4, w // 2), rng.integers(4, h // 2)
            cv2.rectangle(f, (int(x), int(y)), (int(min(w - 6, x + w // 2)), int(min(h - 6, y + h // 3))), (230, 230, 230), 2)
            cv2.putText(f, 'ITEM  MAGIC', (int(x) + 6, int(y) + 20), 0, .4, (255, 255, 255), 1)
        fr = [f] * n
    return fr


def console(rng, kind, analog, n=24):
    """黒枠付きの映像。戻り値は (フレーム, 正解)"""
    nat = [(256, 224), (320, 240), (640, 480), (640, 448), (256, 240)][rng.integers(5)]
    g = game(rng, kind, *nat, n)
    h = int(rng.integers(900, 1076)); w = int(min(1900, h * rng.uniform(1.2, 1.42)))
    l = int(rng.integers(4, W - w - 3)) if rng.random() < .3 else int((W - w) / 2 + rng.integers(-40, 41))
    t = int(rng.integers(0, H - h + 1))
    bl = int(rng.integers(0, 18)) if analog else 0
    sig = rng.uniform(1, 3.5) if analog else 0
    floor = bl + (int(rng.integers(0, 4)) if analog else 0)
    junk = analog and rng.random() < .25
    out = []
    for f in g:
        c = cv2.resize(f, (w, h), interpolation=cv2.INTER_LINEAR if analog else cv2.INTER_NEAREST)
        F = np.full((H, W, 3), bl, np.float32); F[t:t + h, l:l + w] = np.maximum(c, 0) * (1 - floor / 255) + floor
        if analog: F = cv2.GaussianBlur(F, (5, 1), rng.uniform(.4, .9))
        if junk: F[:, 1] = 150
        if sig: F += cv2.resize(rng.normal(0, sig, (H, W // 2)).astype(np.float32), (W, H), interpolation=cv2.INTER_NEAREST)[..., None]
        out.append(np.clip(F, 0, 255).astype(np.uint8))
    return out, (l, t, l + w, t + h)


def desktop(rng, kind, wall, n=24):
    nat = [(640, 480), (800, 600), (960, 720), (1280, 720), (1280, 960), (640, 400), (720, 480)][rng.integers(7)]
    g = game(rng, kind, *nat, n)
    B = np.zeros((H, W, 3), np.uint8)
    if wall == 'solid': B[:] = rng.integers(0, 200, 3)
    elif wall == 'grad': B[:] = (np.linspace(40, 200, W)[None, :, None] * np.array([1, .6, .3])).astype(np.uint8)
    elif wall == 'photo': B = cv2.resize(PH[rng.integers(len(PH))], (W, H))
    for i in range(rng.integers(0, 9)):  # アイコン
        y = 20 + i * 100; B[y:y + 48, 20:68] = rng.integers(0, 255, 3); cv2.putText(B, 'icon', (20, y + 66), 0, .45, (255, 255, 255), 1)
    if rng.random() < .4:  # 別のウィンドウ
        x, y = int(rng.integers(0, 1300)), int(rng.integers(0, 500)); cv2.rectangle(B, (x, y), (x + 560, y + 420), (250, 250, 250), -1)
        for k in range(12): cv2.putText(B, 'LiveSplit notes text', (x + 12, y + 40 + k * 26), 0, .5, (30, 30, 30), 1)
    B[H - 48:] = 32 if rng.random() < .5 else 238; B[H - 40:H - 10, 860:1060] = 120
    title = 31; bar = 20 if rng.random() < .35 else 0
    w, h = nat
    l = int(rng.integers(2, W - w - 2)); t = int(rng.integers(title + bar + 2, max(title + bar + 3, H - 48 - h - 1)))
    if t + h > H - 49: t = H - 49 - h
    if t - title - bar < 1: return desktop(rng, kind, wall, n)
    cv2.rectangle(B, (l - 1, t - title - bar - 1), (l + w, t + h), (90, 90, 90), 1)
    tc = 255 if rng.random() < .5 else 32
    B[t - title - bar:t - bar, l:l + w] = tc; cv2.putText(B, 'Game Window', (l + 30, t - bar - 10), 0, .5, (255 - tc,) * 3, 1)
    if bar: B[t - bar:t, l:l + w] = 240; cv2.putText(B, 'File  Option', (l + 8, t - 6), 0, .45, (0, 0, 0), 1)
    out = []
    for i, f in enumerate(g):
        F = B.copy(); F[t:t + h, l:l + w] = f
        if i > n // 2: cv2.putText(F, '18:54', (1850, H - 20), 0, .5, (128, 128, 128), 1)
        out.append(F)
    return out, (l, t, l + w, t + h)


def bloom(rng, dark):
    """Windows 11 の既定の壁紙に似せた、青い花びらの重なり（本物の画像は使わない）"""
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    top, bottom = ((60, 25, 5), (25, 8, 0)) if dark else ((250, 232, 214), (238, 205, 170))
    t = (yy / H)[..., None]
    B = np.array(top, np.float32) * (1 - t) + np.array(bottom, np.float32) * t
    cx, cy = W / 2 + rng.integers(-60, 60), H * .62
    for i in range(26):
        a = rng.uniform(0, 2 * np.pi); d = rng.uniform(60, 330)
        px, py = cx + np.cos(a) * d, cy + np.sin(a) * d * .8
        ra, rb, th = rng.uniform(200, 380), rng.uniform(60, 150), a + rng.uniform(-.7, .7)
        u = ((xx - px) * np.cos(th) + (yy - py) * np.sin(th)) / ra
        v = (-(xx - px) * np.sin(th) + (yy - py) * np.cos(th)) / rb
        r = u * u + v * v
        shade = np.clip(.35 + .65 * (v * .5 + .5) * (1 - .3 * u), 0, 1)[..., None]
        lo, hi = ((90, 25, 0), (255, 130, 30)) if dark else ((200, 70, 0), (255, 190, 90))
        col = np.array(lo, np.float32) * (1 - shade) + np.array(hi, np.float32) * shade
        m = np.clip((1 - r) * 60, 0, 1)[..., None]  # 縁ははっきり、中はなめらか
        B = B * (1 - m) + col * m
    return np.clip(B, 0, 255)


def win11(rng, kind, dark, n=24):
    """Windows 11 風。角丸・影・半透明のタスクバーとタイトルバー、表示倍率つき"""
    B = bloom(rng, dark)
    dpi = [1, 1, 1.25, 1.5][rng.integers(4)]
    nat = [(640, 480), (800, 600), (960, 720), (1280, 720), (1024, 768), (640, 400)][rng.integers(6)]
    bar, title, rad = int(48 * dpi), int(32 * dpi), int(8 * dpi)
    base = 32. if dark else 243.
    B[H - bar:] = cv2.GaussianBlur(B[H - bar:], (0, 0), 40) * .15 + base * .85  # タスクバー
    B[H - bar] = base * .85 + 20
    for i in range(9):
        x = W // 2 - 220 + i * 48; B[H - bar + 12:H - bar + 36, x:x + 24] = rng.integers(0, 255, 3)
    w, h = nat
    if title + h > H - bar - 4: return win11(rng, kind, dark, n)
    l = int(rng.integers(2, W - w - 2)); t = int(rng.integers(title + 2, H - bar - h))
    m = np.zeros((H, W), np.float32); cv2.rectangle(m, (l, t - title + 8), (l + w, min(H, t + h + 8)), 1, -1)
    B = B * (1 - .45 * cv2.GaussianBlur(m, (0, 0), 16 * dpi))[..., None]  # 影
    tint = base * .9 + B[t - title:t, l:l + w].mean((0, 1)) * .1
    g = game(rng, kind, *nat, n)
    def rounded(x0, y0, x1, y1, r):
        k = np.zeros((H, W), np.uint8)
        cv2.rectangle(k, (x0 + r, y0), (x1 - r - 1, y1 - 1), 255, -1); cv2.rectangle(k, (x0, y0 + r), (x1 - 1, y1 - r - 1), 255, -1)
        for cx in (x0 + r, x1 - r - 1):
            for cy in (y0 + r, y1 - r - 1): cv2.circle(k, (cx, cy), r, 255, -1, cv2.LINE_AA)
        return (k / 255.)[..., None].astype(np.float32)
    outer, inner = rounded(l - 1, t - title - 1, l + w + 1, t + h + 1, rad), rounded(l, t - title, l + w, t + h, rad)
    border = 70. if dark else 190.
    out = []
    for f in g:
        C = np.zeros((H, W, 3), np.uint8); C[t - title:t, l:l + w] = tint; C[t:t + h, l:l + w] = f
        cv2.putText(C, 'Game Window', (l + 36, t - title // 3), 0, .45 * dpi, (255 - base,) * 3, 1, cv2.LINE_AA)
        cv2.putText(C, 'x', (l + w - 28, t - title // 3), 0, .5 * dpi, (255 - base,) * 3, 1, cv2.LINE_AA)
        F = B * (1 - outer) + border * outer
        F = F * (1 - inner) + C * inner
        out.append(np.clip(F, 0, 255).astype(np.uint8))
    return out, (l, t, l + w, t + h)


def full(rng, kind, n=24):
    nat = [(1920, 1080), (640, 360), (1280, 720)][rng.integers(3)]
    return [cv2.resize(f, (W, H), interpolation=cv2.INTER_NEAREST) for f in game(rng, kind, *nat, n)], (0, 0, W, H)


if __name__ == '__main__':
    N = int(sys.argv[2]) if len(sys.argv) > 2 else 12
    seed = int(sys.argv[3]) if len(sys.argv) > 3 else 1
    cases = {}
    for k in ('tiles', 'photo', 'menu', 'stars', 'dark', 'verydark'):
        cases[f'黒枠 デジタル {k}'] = lambda r, k=k: console(r, k, False)
        cases[f'黒枠 アナログ {k}'] = lambda r, k=k: console(r, k, True)
    for wl in ('solid', 'grad', 'photo', 'black'):
        for k in ('tiles', 'photo', 'menu', 'dark'):
            cases[f'窓 {wl} {k}'] = lambda r, k=k, wl=wl: desktop(r, k, wl)
    for dk in (False, True):
        for k in ('tiles', 'photo', 'menu', 'stars', 'dark', 'verydark'):
            cases[f'Win11{"ダーク" if dk else "ライト"} {k}'] = lambda r, k=k, dk=dk: win11(r, k, dk)
    for k in ('tiles', 'photo', 'menu', 'stars', 'dark'):
        cases[f'全画面 {k}'] = lambda r, k=k: full(r, k)
    verbose = os.environ.get('V')
    print(f'{"条件":<22} 一発±1px  一発±2px  候補内±2px  誤差>2pxで警告なし')
    only = os.environ.get('ONLY', '')
    for ci, (name, make) in enumerate(cases.items()):
        if only not in name: continue
        ex = ok = alt = silent = 0; T = 0
        for i in range(N):
            rng = np.random.default_rng([seed, ci, i])
            fr, gt = make(rng)
            t0 = time.time(); dark, c = detect(fr); T += time.time() - t0
            err = [max(abs(a - b) for a, b in zip(x[:4], gt)) for x in c]
            good = err[0] <= 2; ex += err[0] <= 1; ok += good; alt += min(err) <= 2
            silent += not good and not dark and c[0][5] == 0
            if verbose and not good: print('   ', i, gt, c[:3], 'dark' if dark else '')
        print(f'{name:<22} {ex:>3}/{N}   {ok:>3}/{N}   {alt:>3}/{N}   {silent:>3}   {T/N*1000:.0f}ms')
