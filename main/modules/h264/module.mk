# module H264 (docs/MODULES.md 8.6, docs/DATV_VIDEO.md): the vendored FFmpeg H.264 subset (main/h264/SOURCES.txt) + the module's
# own code (vdec / vdraw / vlibc / vlibc_str / vstubs) + the table h264_mod.c. Paths from main/firmware; needs main/h264/h264.mk
# (H264_LIST, H264_FFCF, H264_OWNCF, H264_HOT) included before this file. Its own run-time (h264_rt.c): vlibc has the C library.
MOD_h264_SRCS      := $(addprefix ../h264/ffmpeg/,$(H264_LIST)) $(addprefix ../h264/,vdec.c vdraw.c vlibc.c vlibc_str.c vstubs.c) \
                      ../modules/h264/h264_mod.c
MOD_h264_RT        := ../modules/h264/h264_rt.c
MOD_h264_CFLAGS    :=
MOD_h264_FILEFLAGS  = $(if $(findstring /h264/ffmpeg/,$<),$(H264_FFCF) -DO705_MOD=1 $(if $(filter $(patsubst ../h264/ffmpeg/%,%,$<),$(H264_HOT)),-O2,-Os),$(H264_OWNCF) -I../modules/include -I../modules/h264)
