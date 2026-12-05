"""Fetch identical font revisions for the Linux and Windows comparison runs."""
import hashlib
from pathlib import Path
import sys
from urllib.request import urlretrieve


destination = Path(sys.argv[1])
destination.mkdir(parents=True, exist_ok=True)
root = "https://raw.githubusercontent.com/notofonts"
latin_and_myanmar = f"{root}/noto-fonts/ffebf8c1ee449e544955a7e813c54f9b73848eac/hinted/ttf"
cjk = f"{root}/noto-cjk/f8d157532fbfaeda587e826d4cd5b21a49186f7c/Sans/OTF/Japanese"
for url in (
    f"{latin_and_myanmar}/NotoSans/NotoSans-Regular.ttf",
    f"{latin_and_myanmar}/NotoSansMyanmar/NotoSansMyanmar-Regular.ttf",
    f"{cjk}/NotoSansCJKjp-Regular.otf",
):
    path = destination / url.rsplit("/", 1)[1]
    urlretrieve(url, path)
    print(hashlib.sha256(path.read_bytes()).hexdigest(), path.name)
