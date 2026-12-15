"""Build step: a web page gzip'd (fixed mtime, so the same page gives the same bytes).

    gzip_page.py SRC [SRC ...] DST   (several sources are joined, one after the other)"""
import gzip
import sys

*srcs, dst = sys.argv[1:]
data = b""
for src in srcs:
    with open(src, "rb") as f:
        data += f.read() + (b"\n" if len(srcs) > 1 else b"")
with open(dst, "wb") as f:
    f.write(gzip.compress(data, compresslevel=9, mtime=0))
