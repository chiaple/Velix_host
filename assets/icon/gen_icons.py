# 从原图生成应用图标：在 assets/icon 目录下运行 python3 gen_icons.py
# 依赖：Pillow
#   source.png -> velix.icns     macOS 的 Dock / Finder 图标
#   source.png -> velix.ico      Windows 的 exe / 任务栏图标
#   source.png -> app-icon.png   程序运行时的窗口图标
# 原图的透明效果原样保留(不铺底色、不裁圆角、不加阴影)。
# 换图标只要替换 source.png(正方形，越大越清晰，建议 1024×1024)再运行本脚本
from PIL import Image


def macos(src, size):
    # macOS 规范：1024 画布里图标主体 824×824 居中，四周留白，在 Dock 里才跟别的图标一样大
    canvas = 1024
    body = 824
    offset = (canvas - body) // 2
    out = Image.new("RGBA", (canvas, canvas), (0, 0, 0, 0))
    out.alpha_composite(src.resize((body, body), Image.LANCZOS), (offset, offset))
    return out.resize((size, size), Image.LANCZOS)


src = Image.open("source.png").convert("RGBA")

mac = [macos(src, s) for s in (1024, 512, 256, 128, 64, 32, 16)]
mac[0].save("velix.icns", append_images=mac[1:])

win_sizes = (256, 128, 64, 48, 32, 24, 16)
win = [src.resize((s, s), Image.LANCZOS) for s in win_sizes]
win[0].save("velix.ico", sizes=[(s, s) for s in win_sizes], append_images=win[1:])

src.resize((256, 256), Image.LANCZOS).save("app-icon.png")

print("已生成 velix.icns、velix.ico、app-icon.png")
