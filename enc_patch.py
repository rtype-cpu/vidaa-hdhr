"""Adds our own filter (src/vf_tvgpu.c: deinterlacing and scaling on the TV's graphics chip) to the
FFmpeg source tree, so that configure and build.py see it like any other filter.
Also the TV's hardware H.264 encoder (src/tvenc.c) and the timed sound format (src/tvpcm.c).
Run before configuring a converter build (build_converter.py does):

    python enc_patch.py [FFmpeg source folder, default vendor/ffmpeg-7.1.1]

Running it again is harmless: the three source files are copied afresh and the registrations are added
only if they are not there."""
import io
import os
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
FF = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(HERE, "vendor", "ffmpeg-7.1.1")
if not os.path.isfile(os.path.join(FF, "configure")):
    sys.exit("No FFmpeg source tree at %s" % FF)
LAVFI = os.path.join(FF, "libavfilter")

shutil.copyfile(os.path.join(HERE, "src", "vf_tvgpu.c"), os.path.join(LAVFI, "vf_tvgpu.c"))

p = os.path.join(LAVFI, "allfilters.c")
s = io.open(p, encoding="utf-8").read()
if "ff_vf_tvgpu" not in s:
    anchor = "extern const AVFilter ff_vf_separatefields;\n"
    assert anchor in s
    s = s.replace(anchor, anchor + "extern const AVFilter ff_vf_tvgpu;\n")
    io.open(p, "w", encoding="utf-8", newline="\n").write(s)

p = os.path.join(LAVFI, "Makefile")
s = io.open(p, encoding="utf-8").read()
if "vf_tvgpu.o" not in s:
    anchor = "OBJS-$(CONFIG_SEPARATEFIELDS_FILTER)         += vf_separatefields.o\n"
    assert anchor in s
    s = s.replace(anchor, anchor + "OBJS-$(CONFIG_TVGPU_FILTER)                  += vf_tvgpu.o\n")
    io.open(p, "w", encoding="utf-8", newline="\n").write(s)
print("vf_tvgpu.c is in place and registered")

# our hardware H.264 encoder for the TV (src/tvenc.c)
LAVC = os.path.join(FF, "libavcodec")
shutil.copyfile(os.path.join(HERE, "src", "tvenc.c"), os.path.join(LAVC, "tvenc.c"))
p = os.path.join(LAVC, "allcodecs.c")
s = io.open(p, encoding="utf-8").read()
if "ff_h264_tvenc_encoder" not in s:
    anchor = "extern const FFCodec ff_h264_v4l2m2m_encoder;"
    assert anchor in s
    s = s.replace(anchor, anchor + chr(10) + "extern const FFCodec ff_h264_tvenc_encoder;")
    io.open(p, "w", encoding="utf-8", newline=chr(10)).write(s)
p = os.path.join(LAVC, "Makefile")
s = io.open(p, encoding="utf-8").read()
if "tvenc.o" not in s:
    anchor = "OBJS-$(CONFIG_ZMBV_ENCODER)            += zmbvenc.o"
    assert anchor in s
    s = s.replace(anchor, anchor + chr(10) + "OBJS-$(CONFIG_H264_TVENC_ENCODER)      += tvenc.o")
    io.open(p, "w", encoding="utf-8", newline=chr(10)).write(s)
print("tvenc.c is in place and registered")

# our timed raw sound output for the graphics helper (src/tvpcm.c)
LAVF = os.path.join(FF, "libavformat")
shutil.copyfile(os.path.join(HERE, "src", "tvpcm.c"), os.path.join(LAVF, "tvpcm.c"))
p = os.path.join(LAVF, "allformats.c")
s = io.open(p, encoding="utf-8").read()
if "ff_tvpcm_muxer" not in s:
    anchor = "extern const FFOutputFormat ff_data_muxer;"
    assert anchor in s
    s = s.replace(anchor, anchor + chr(10) + "extern const FFOutputFormat ff_tvpcm_muxer;")
    io.open(p, "w", encoding="utf-8", newline=chr(10)).write(s)
p = os.path.join(LAVF, "Makefile")
s = io.open(p, encoding="utf-8").read()
if "tvpcm.o" not in s:
    anchor = "OBJS-$(CONFIG_DATA_MUXER)                += rawenc.o"
    assert anchor in s
    s = s.replace(anchor, anchor + chr(10) + "OBJS-$(CONFIG_TVPCM_MUXER)               += tvpcm.o")
    io.open(p, "w", encoding="utf-8", newline=chr(10)).write(s)
print("tvpcm.c is in place and registered")
