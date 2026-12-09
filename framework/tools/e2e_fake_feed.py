#!/usr/bin/env python3
"""生成 E2E 假 RSS：320x240 彩色测试图 + feed.xml，供本地 proxy 抓取。"""
import sys
from pathlib import Path
from PIL import Image, ImageDraw
from datetime import datetime, timezone, timedelta

OUT = Path(sys.argv[1] if len(sys.argv) > 1 else "data/e2e/feed")
COUNT = 6
COLORS = [
    (46, 100, 160), (150, 60, 60), (60, 130, 70), (130, 100, 40),
    (90, 60, 140), (40, 110, 130),
]

OUT.mkdir(parents=True, exist_ok=True)
now = datetime.now(timezone.utc)
entries = []
for i in range(COUNT):
    img = Image.new("RGB", (320, 240), COLORS[i % len(COLORS)])
    draw = ImageDraw.Draw(img)
    for y in range(0, 240, 24):
        draw.line([(0, y), (320, y)], fill=(255, 255, 255), width=1)
    for x in range(0, 320, 40):
        draw.line([(x, 0), (x, 240)], fill=(0, 0, 0), width=1)
    draw.rectangle([120, 90, 200, 150], outline=(255, 255, 0), width=4)
    draw.text((16, 20), f"DIBAO E2E #{i + 1}", fill=(255, 255, 255))
    name = f"img{i + 1}.jpg"
    img.save(OUT / name, "JPEG", quality=82)
    published = now - timedelta(hours=i * 2 + 1)
    entries.append((i, name, published))

items = []
for i, name, published in entries:
    items.append(f"""    <item>
        <title>E2E 测试条目 {i + 1}：架构重构验证内容</title>
        <link>http://127.0.0.1:8090/{name}</link>
        <guid isPermaLink="false">dibao-e2e-{i + 1}</guid>
        <pubDate>{published.strftime("%a, %d %b %Y %H:%M:%S GMT")}</pubDate>
        <description>refactor framework 端到端条目 {i + 1}</description>
        <enclosure url="http://127.0.0.1:8090/{name}" type="image/jpeg" length="{(OUT / name).stat().st_size}" />
    </item>""")

xml = f"""<?xml version="1.0" encoding="UTF-8"?>
<rss version="2.0">
  <channel>
    <title>Dibao E2E Feed</title>
    <link>http://127.0.0.1:8090/</link>
    <description>framework 固件端到端联调专用源</description>
{chr(10).join(items)}
  </channel>
</rss>
"""
(OUT / "feed.xml").write_text(xml, encoding="utf-8")
print(f"生成 {COUNT} 张图 + feed.xml 于 {OUT}")
