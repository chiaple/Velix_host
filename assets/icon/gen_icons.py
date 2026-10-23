# 从 SVG 生成应用图标：在 assets/icon 目录下运行 python3 gen_icons.py
# 依赖：rsvg-convert(librsvg)、Pillow
#   velix-macos.svg -> velix.icns   macOS 的 Dock / Finder 图标(按 macOS 规范四周留白)
#   velix.svg       -> velix.ico    Windows 的 exe / 任务栏图标(满幅)
# 源图来自 Velix 仓库的 assets/logo/velix-icon-dark.svg 和 velix-icon.svg
import io
import subprocess

from PIL import Image


def render(svg, size):
    png = subprocess.run(["rsvg-convert", "-w", str(size), "-h", str(size), svg],
                         check=True, capture_output=True).stdout
    return Image.open(io.BytesIO(png)).convert("RGBA")


# 每个尺寸单独从矢量图渲染，比从大图缩小更清晰
mac = [render("velix-macos.svg", s) for s in (1024, 512, 256, 128, 64, 32, 16)]
mac[0].save("velix.icns", append_images=mac[1:])

win_sizes = (256, 128, 64, 48, 32, 24, 16)
win = [render("velix.svg", s) for s in win_sizes]
win[0].save("velix.ico", sizes=[(s, s) for s in win_sizes], append_images=win[1:])

print("已生成 velix.icns、velix.ico")
